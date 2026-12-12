/*
 * vmm.c - Minimal KVM VMM: runs a flat guest binary or boots a Linux kernel
 *
 * Flow:
 *   open /dev/kvm -> create VM -> map guest memory -> create vCPU
 *   -> load guest binary -> set up registers -> KVM_RUN loop (handle VM exits)
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <linux/kvm.h>

#include "console.h"
#include "linux_boot.h"
#include "uart.h"

#define FLAT_MEM_SIZE   (2u << 20)      /* 2 MiB */
#define LINUX_MEM_SIZE  (512u << 20)    /* 512 MiB, at most 1 GiB (see setup_long_mode) */
#define LARGE_PAGE_SIZE (2u << 20)
#define GUEST_LOAD_ADDR 0x1000      /* guest physical address of the guest code */
#define GUEST_MAX_SIZE  0x6000      /* image must end below the stack page */
#define GUEST_STACK_TOP 0x8000      /* stack page: 0x7000-0x7fff */
#define GDT_ADDR        0x500
#define PML4_ADDR       0x10000
#define PDPT_ADDR       0x11000
#define PD_ADDR         0x12000
#define COM1_PORT       0x3f8
#define COM1_IRQ        4

#define KBD_CMD_PORT    0x64    /* keyboard controller, also resets the CPU */
#define KBD_CMD_RESET   0xfe

/* Hypercalls: keep in sync with guest/hypercall.inc */
#define HC_PORT         0x600
#define HC_EXIT         1
#define HC_WRITE        2
#define HC_ERROR        0xffffffffu

/* Segment selectors: GDT index * 8 */
#define SEL_CODE 0x08
#define SEL_DATA 0x10

/* Control register, EFER and page table bits (Intel SDM Vol. 3) */
#define CR0_PE   (1ull << 0)    /* protected mode enable */
#define CR0_ET   (1ull << 4)    /* hardwired to 1 on modern CPUs */
#define CR0_PG   (1ull << 31)   /* paging enable */
#define CR4_PAE  (1ull << 5)    /* required for long mode */
#define EFER_LME (1ull << 8)    /* long mode enable */
#define EFER_LMA (1ull << 10)   /* long mode active */

#define PTE_P    (1ull << 0)    /* present */
#define PTE_RW   (1ull << 1)    /* writable */
#define PTE_PS   (1ull << 7)    /* 2 MiB page when set in a PD entry */

#define MAX_CPUID_ENTRIES 256

/* reboot=k: reset through the keyboard controller, which we intercept.
 * panic=-1: reset right away on a kernel panic instead of hanging. */
#define DEFAULT_CMDLINE "console=ttyS0 loglevel=7 reboot=k panic=-1"

enum cpu_mode { MODE_REAL, MODE_PROT, MODE_LONG, MODE_LINUX };

#define die(msg) do { perror(msg); exit(1); } while (0)

struct vm {
    int kvm_fd;
    int vm_fd;
    int vcpu_fd;
    uint8_t *mem;           /* guest physical memory as seen by the host */
    size_t mem_size;
    struct kvm_run *run;    /* exit info area shared with the vCPU */
    size_t run_size;
    struct uart com1;
    int log_unhandled_io;
    int exited;             /* the guest asked to stop */
    int exit_status;
};

/* Drive an input pin of the in-kernel interrupt controller. Also wakes the
 * vCPU if it is sleeping in hlt. Safe to call from any thread. */
static void set_com1_irq(void *opaque, int level)
{
    struct vm *vm = opaque;
    struct kvm_irq_level irq = { .irq = COM1_IRQ, .level = (uint32_t)level };
    if (ioctl(vm->vm_fd, KVM_IRQ_LINE, &irq) < 0)
        die("KVM_IRQ_LINE");
}

/*
 * A new vCPU has an empty CPUID table, i.e. a CPU with no features at all.
 * Expose everything the host KVM supports, so that the guest has long mode.
 */
static void setup_cpuid(struct vm *vm)
{
    struct kvm_cpuid2 *cpuid;
    cpuid = calloc(1, sizeof(*cpuid) + MAX_CPUID_ENTRIES * sizeof(cpuid->entries[0]));
    if (!cpuid)
        die("calloc cpuid");

    cpuid->nent = MAX_CPUID_ENTRIES;
    if (ioctl(vm->kvm_fd, KVM_GET_SUPPORTED_CPUID, cpuid) < 0)
        die("KVM_GET_SUPPORTED_CPUID");

    /* These fields hold the APIC ID of whichever host CPU ran the ioctl.
     * Our only vCPU has APIC ID 0. */
    for (uint32_t i = 0; i < cpuid->nent; i++) {
        struct kvm_cpuid_entry2 *e = &cpuid->entries[i];
        if (e->function == 0x1)
            e->ebx &= 0x00ffffff;
        else if (e->function == 0xb || e->function == 0x1f)
            e->edx = 0;
    }

    if (ioctl(vm->vcpu_fd, KVM_SET_CPUID2, cpuid) < 0)
        die("KVM_SET_CPUID2");
    free(cpuid);
}

static void vm_init(struct vm *vm, size_t mem_size)
{
    vm->mem_size = mem_size;
    uart_init(&vm->com1, set_com1_irq, vm);

    vm->kvm_fd = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (vm->kvm_fd < 0)
        die("open /dev/kvm");

    int api = ioctl(vm->kvm_fd, KVM_GET_API_VERSION, 0);
    if (api != KVM_API_VERSION) {
        fprintf(stderr, "KVM API version %d, expected %d\n", api, KVM_API_VERSION);
        exit(1);
    }

    vm->vm_fd = ioctl(vm->kvm_fd, KVM_CREATE_VM, 0);
    if (vm->vm_fd < 0)
        die("KVM_CREATE_VM");

    /* TSS region needed for real mode on Intel CPUs without unrestricted guest.
     * Placed just below 4 GiB so it does not overlap guest RAM. */
    if (ioctl(vm->vm_fd, KVM_SET_TSS_ADDR, 0xfffbd000) < 0)
        die("KVM_SET_TSS_ADDR");

    /* In-kernel PIC, IOAPIC and local APIC. Must exist before the vCPU does.
     * From here on hlt sleeps inside KVM_RUN instead of exiting to us. */
    if (ioctl(vm->vm_fd, KVM_CREATE_IRQCHIP, 0) < 0)
        die("KVM_CREATE_IRQCHIP");

    /* In-kernel PIT (ports 0x40-0x43), wired to IRQ 0. The flag adds port 0x61,
     * which Linux uses to calibrate the TSC against PIT channel 2. */
    struct kvm_pit_config pit = { .flags = KVM_PIT_SPEAKER_DUMMY };
    if (ioctl(vm->vm_fd, KVM_CREATE_PIT2, &pit) < 0)
        die("KVM_CREATE_PIT2");

    /* Guest RAM: anonymous mmap registered as slot 0 */
    vm->mem = mmap(NULL, mem_size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (vm->mem == MAP_FAILED)
        die("mmap guest memory");

    struct kvm_userspace_memory_region region = {
        .slot            = 0,
        .flags           = 0,
        .guest_phys_addr = 0,
        .memory_size     = mem_size,
        .userspace_addr  = (uint64_t)(uintptr_t)vm->mem,
    };
    if (ioctl(vm->vm_fd, KVM_SET_USER_MEMORY_REGION, &region) < 0)
        die("KVM_SET_USER_MEMORY_REGION");

    /* Create vCPU 0 and map its shared kvm_run area */
    vm->vcpu_fd = ioctl(vm->vm_fd, KVM_CREATE_VCPU, 0);
    if (vm->vcpu_fd < 0)
        die("KVM_CREATE_VCPU");
    setup_cpuid(vm);

    int sz = ioctl(vm->kvm_fd, KVM_GET_VCPU_MMAP_SIZE, 0);
    if (sz <= 0)
        die("KVM_GET_VCPU_MMAP_SIZE");
    vm->run_size = (size_t)sz;

    vm->run = mmap(NULL, vm->run_size, PROT_READ | PROT_WRITE, MAP_SHARED,
                   vm->vcpu_fd, 0);
    if (vm->run == MAP_FAILED)
        die("mmap kvm_run");
}

static void load_guest(struct vm *vm, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die(path);

    /* Read one extra byte so an oversized image is detected */
    size_t max = GUEST_MAX_SIZE;
    size_t n = fread(vm->mem + GUEST_LOAD_ADDR, 1, max + 1, f);
    if (ferror(f))
        die("fread guest");
    if (n > max) {
        fprintf(stderr, "guest image too large (> %zu bytes)\n", max);
        exit(1);
    }
    fclose(f);
    printf("[vmm] loaded %zu bytes at 0x%x\n", n, GUEST_LOAD_ADDR);
}

static void setup_real_mode(struct kvm_sregs *sregs)
{
    /* After reset, CS is 0xf000 with base 0xffff0000 (reset vector).
     * There is no BIOS here, so zero CS to make physical address == IP. */
    sregs->cs.selector = 0;
    sregs->cs.base     = 0;
}

/* Pack a segment into the 8-byte descriptor format the CPU reads from the GDT */
static uint64_t encode_descriptor(const struct kvm_segment *seg)
{
    uint64_t base  = seg->base;
    uint64_t limit = seg->g ? seg->limit >> 12 : seg->limit;

    return (limit & 0xffff)
         | (base & 0xffffff)            << 16
         | (uint64_t)seg->type          << 40
         | (uint64_t)seg->s             << 44
         | (uint64_t)seg->dpl           << 45
         | (uint64_t)seg->present       << 47
         | ((limit >> 16) & 0xf)        << 48
         | (uint64_t)seg->avl           << 52
         | (uint64_t)seg->l             << 53
         | (uint64_t)seg->db            << 54
         | (uint64_t)seg->g             << 55
         | ((base >> 24) & 0xff)        << 56;
}

/*
 * Flat segments: base 0, limit 4 GiB, ring 0.
 *
 * The CPU runs from the hidden descriptor cache, which KVM_SET_SREGS fills
 * directly. The GDT in guest memory is only read when the guest reloads a
 * segment register, so both must describe the same segments.
 */
static void setup_segments(struct vm *vm, struct kvm_sregs *sregs, int long_mode,
                           uint16_t code_sel, uint16_t data_sel)
{
    struct kvm_segment code = {
        .base     = 0,
        .limit    = 0xffffffff,
        .selector = code_sel,
        .type     = 0xb,            /* execute/read, accessed */
        .present  = 1,
        .s        = 1,              /* code/data, not a system segment */
        .db       = !long_mode,     /* must be 0 when L is 1 */
        .l        = long_mode,      /* 64-bit code segment */
        .g        = 1,              /* limit counted in 4 KiB units */
    };
    struct kvm_segment data = code;
    data.selector = data_sel;
    data.type     = 0x3;            /* read/write, accessed */
    data.db       = 1;
    data.l        = 0;

    uint64_t gdt[4] = { 0 };    /* entry 0 is always the null descriptor */
    gdt[code_sel / 8] = encode_descriptor(&code);
    gdt[data_sel / 8] = encode_descriptor(&data);
    memcpy(vm->mem + GDT_ADDR, gdt, sizeof(gdt));

    sregs->gdt.base  = GDT_ADDR;
    sregs->gdt.limit = sizeof(gdt) - 1;
    sregs->cs = code;
    sregs->ds = sregs->es = sregs->fs = sregs->gs = sregs->ss = data;
}

static void setup_protected_mode(struct vm *vm, struct kvm_sregs *sregs)
{
    setup_segments(vm, sregs, 0, SEL_CODE, SEL_DATA);
    sregs->cr0 = CR0_PE | CR0_ET;
}

static void setup_long_mode(struct vm *vm, struct kvm_sregs *sregs,
                            uint16_t code_sel, uint16_t data_sel)
{
    setup_segments(vm, sregs, 1, code_sel, data_sel);

    /* Identity map all of guest RAM with 2 MiB pages:
     * PML4[0] -> PDPT[0] -> PD[0..n] -> physical 0..n * 2 MiB
     * One PD has 512 entries, which limits RAM to 1 GiB. */
    uint64_t *pml4 = (uint64_t *)(vm->mem + PML4_ADDR);
    uint64_t *pdpt = (uint64_t *)(vm->mem + PDPT_ADDR);
    uint64_t *pd   = (uint64_t *)(vm->mem + PD_ADDR);
    pml4[0] = PDPT_ADDR | PTE_P | PTE_RW;
    pdpt[0] = PD_ADDR   | PTE_P | PTE_RW;
    for (uint64_t i = 0; i < vm->mem_size / LARGE_PAGE_SIZE; i++)
        pd[i] = (i * LARGE_PAGE_SIZE) | PTE_P | PTE_RW | PTE_PS;

    sregs->cr3  = PML4_ADDR;
    sregs->cr4  = CR4_PAE;
    sregs->cr0  = CR0_PE | CR0_ET | CR0_PG;
    /* On real hardware the CPU sets LMA itself once LME and PG are both on.
     * Here the final state is written directly, so LMA must be set too. */
    sregs->efer = EFER_LME | EFER_LMA;
}

static void setup_cpu(struct vm *vm, enum cpu_mode mode, uint64_t entry)
{
    struct kvm_sregs sregs;
    if (ioctl(vm->vcpu_fd, KVM_GET_SREGS, &sregs) < 0)
        die("KVM_GET_SREGS");

    switch (mode) {
    case MODE_REAL:
        setup_real_mode(&sregs);
        break;
    case MODE_PROT:
        setup_protected_mode(vm, &sregs);
        break;
    case MODE_LONG:
        setup_long_mode(vm, &sregs, SEL_CODE, SEL_DATA);
        break;
    case MODE_LINUX:
        setup_long_mode(vm, &sregs, LINUX_SEL_CODE, LINUX_SEL_DATA);
        break;
    }

    if (ioctl(vm->vcpu_fd, KVM_SET_SREGS, &sregs) < 0)
        die("KVM_SET_SREGS");

    struct kvm_regs regs;
    memset(&regs, 0, sizeof(regs));
    regs.rip    = entry;
    regs.rflags = 0x2;  /* bit 1 is reserved and must be 1 */
    regs.rsp    = GUEST_STACK_TOP;
    if (mode == MODE_LINUX)
        regs.rsi = BOOT_PARAMS_ADDR;
    if (ioctl(vm->vcpu_fd, KVM_SET_REGS, &regs) < 0)
        die("KVM_SET_REGS");
}

/*
 * Hypercalls arrive as a 32-bit IN from HC_PORT, and the value returned to the
 * IN is the result. The vmcall instruction is not usable for this: KVM handles
 * it inside the kernel and never forwards unknown calls to user space.
 */
static uint32_t handle_hypercall(struct vm *vm)
{
    struct kvm_regs regs;
    if (ioctl(vm->vcpu_fd, KVM_GET_REGS, &regs) < 0)
        die("KVM_GET_REGS");

    uint32_t nr   = (uint32_t)regs.rax;
    uint32_t arg0 = (uint32_t)regs.rbx;
    uint32_t arg1 = (uint32_t)regs.rcx;

    switch (nr) {
    case HC_EXIT:
        vm->exited = 1;
        vm->exit_status = arg0 & 0xff;
        return 0;
    case HC_WRITE:
        /* Never trust guest addresses: the buffer must lie inside guest RAM */
        if (arg1 > vm->mem_size || arg0 > vm->mem_size - arg1)
            return HC_ERROR;
        console_write(vm->mem + arg0, arg1);
        return arg1;
    default:
        fprintf(stderr, "[vmm] unknown hypercall %u\n", nr);
        return HC_ERROR;
    }
}

static void handle_io(struct vm *vm)
{
    struct kvm_run *run = vm->run;
    uint8_t *data = (uint8_t *)run + run->io.data_offset;
    int is_out = run->io.direction == KVM_EXIT_IO_OUT;

    if (run->io.port >= COM1_PORT && run->io.port < COM1_PORT + UART_NUM_REGS &&
        run->io.size == 1) {
        unsigned reg = run->io.port - COM1_PORT;
        /* count > 1 for string I/O such as rep outsb */
        for (uint32_t i = 0; i < run->io.count; i++) {
            if (is_out)
                uart_write(&vm->com1, reg, data[i]);
            else
                data[i] = uart_read(&vm->com1, reg);    /* KVM copies this to the guest */
        }
        return;
    }

    if (run->io.port == HC_PORT && !is_out && run->io.size == 4 && run->io.count == 1) {
        uint32_t result = handle_hypercall(vm);
        memcpy(data, &result, sizeof(result));
        return;
    }

    if (run->io.port == KBD_CMD_PORT && is_out && data[0] == KBD_CMD_RESET) {
        printf("[vmm] guest requested a reset\n");
        vm->exited = 1;
        return;
    }

    if (vm->log_unhandled_io)
        fprintf(stderr, "[vmm] unhandled io: %s port=0x%x size=%u count=%u\n",
                is_out ? "out" : "in", run->io.port, run->io.size, run->io.count);
    /* Reading a port with no device behind it returns all ones */
    if (!is_out)
        memset(data, 0xff, (size_t)run->io.size * run->io.count);
}

static void dump_regs(struct vm *vm)
{
    struct kvm_regs r;
    if (ioctl(vm->vcpu_fd, KVM_GET_REGS, &r) < 0)
        return;
    fprintf(stderr, "  rip=0x%llx rsp=0x%llx rax=0x%llx rflags=0x%llx\n",
            r.rip, r.rsp, r.rax, r.rflags);
}

static int run_loop(struct vm *vm)
{
    for (;;) {
        if (ioctl(vm->vcpu_fd, KVM_RUN, 0) < 0) {
            if (errno == EINTR)
                continue;
            die("KVM_RUN");
        }

        switch (vm->run->exit_reason) {
        case KVM_EXIT_IO:
            handle_io(vm);
            if (vm->exited) {
                printf("[vmm] guest exited with status %d\n", vm->exit_status);
                return vm->exit_status;
            }
            break;
        case KVM_EXIT_MMIO:
            /* No memory-mapped devices: reads return all ones, writes are dropped */
            if (!vm->run->mmio.is_write)
                memset(vm->run->mmio.data, 0xff, sizeof(vm->run->mmio.data));
            break;
        case KVM_EXIT_SHUTDOWN:
            fprintf(stderr, "[vmm] guest shutdown (triple fault?)\n");
            dump_regs(vm);
            return 1;
        case KVM_EXIT_FAIL_ENTRY:
            fprintf(stderr, "[vmm] entry failed: reason 0x%llx\n",
                    (unsigned long long)vm->run->fail_entry.hardware_entry_failure_reason);
            return 1;
        case KVM_EXIT_INTERNAL_ERROR:
            fprintf(stderr, "[vmm] internal error: suberror %u\n",
                    vm->run->internal.suberror);
            dump_regs(vm);
            return 1;
        default:
            fprintf(stderr, "[vmm] unhandled exit reason %u\n", vm->run->exit_reason);
            dump_regs(vm);
            return 1;
        }
    }
}

/* Feeds host input to the UART while the vCPU thread is inside KVM_RUN */
static void *input_thread(void *arg)
{
    struct vm *vm = arg;
    uint8_t buf[256];
    int n;

    while ((n = console_read(buf, sizeof(buf))) > 0)
        for (int i = 0; i < n; i++)
            uart_receive(&vm->com1, buf[i]);
    uart_hangup(&vm->com1);
    return NULL;
}

static int parse_mode(const char *name, enum cpu_mode *mode)
{
    if (strcmp(name, "real") == 0)
        *mode = MODE_REAL;
    else if (strcmp(name, "prot") == 0)
        *mode = MODE_PROT;
    else if (strcmp(name, "long") == 0)
        *mode = MODE_LONG;
    else if (strcmp(name, "linux") == 0)
        *mode = MODE_LINUX;
    else
        return -1;
    return 0;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s <real|prot|long> <guest.bin>\n"
            "       %s linux <bzImage> <initramfs> [kernel command line]\n",
            prog, prog);
    exit(1);
}

int main(int argc, char **argv)
{
    enum cpu_mode mode;
    if (argc < 3 || parse_mode(argv[1], &mode) < 0)
        usage(argv[0]);
    if (mode == MODE_LINUX ? (argc != 4 && argc != 5) : argc != 3)
        usage(argv[0]);

    static struct vm vm;    /* static: the input thread may outlive main() */
    uint64_t entry;
    if (mode == MODE_LINUX) {
        vm_init(&vm, LINUX_MEM_SIZE);
        entry = linux_load(vm.mem, vm.mem_size, argv[2], argv[3],
                           argc == 5 ? argv[4] : DEFAULT_CMDLINE);
    } else {
        vm_init(&vm, FLAT_MEM_SIZE);
        load_guest(&vm, argv[2]);
        entry = GUEST_LOAD_ADDR;
        /* Linux probes many legacy ports, so only log these for our own guests */
        vm.log_unhandled_io = 1;
    }
    setup_cpu(&vm, mode, entry);
    console_init();

    pthread_t input;
    int err = pthread_create(&input, NULL, input_thread, &vm);
    if (err) {
        fprintf(stderr, "pthread_create: %s\n", strerror(err));
        return 1;
    }
    return run_loop(&vm);
}
