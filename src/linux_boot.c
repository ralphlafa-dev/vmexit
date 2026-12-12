/*
 * linux_boot.c - Loader for the Linux x86 64-bit boot protocol
 *
 * Reference: Documentation/arch/x86/boot.rst in the kernel tree.
 *
 * bzImage layout:
 *   [ boot sector + real mode setup code ][ 64-bit capable kernel ]
 *   0                                     (setup_sects + 1) * 512
 *
 * The setup code would normally run in real mode and query the BIOS. We skip it
 * and do its job here: fill in boot_params and enter the kernel in long mode.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <asm/bootparam.h>
#include <asm/e820.h>

#include "linux_boot.h"

#define CMDLINE_ADDR     0x14000
#define CMDLINE_MAX      0x1000
#define LOW_RAM_END      0x9fc00    /* above: legacy BIOS data, VGA and ROM area */
#define HIGH_RAM_START   0x100000
#define SETUP_HDR_OFFSET 0x1f1
#define HDR_MAGIC        0x53726448 /* "HdrS" */
#define ENTRY64_OFFSET   0x200
#define LOADER_UNKNOWN   0xff

static void fail(const char *path, const char *why)
{
    fprintf(stderr, "[vmm] %s: %s\n", path, why);
    exit(1);
}

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        exit(1);
    }

    long len = -1;
    if (fseek(f, 0, SEEK_END) == 0)
        len = ftell(f);
    if (len <= 0)
        fail(path, "empty or not a regular file");
    rewind(f);

    uint8_t *buf = malloc((size_t)len);
    if (!buf || fread(buf, 1, (size_t)len, f) != (size_t)len)
        fail(path, "read failed");
    fclose(f);
    *size = (size_t)len;
    return buf;
}

static void add_e820(struct boot_params *bp, uint64_t start, uint64_t end)
{
    struct boot_e820_entry *e = &bp->e820_table[bp->e820_entries++];
    e->addr = start;
    e->size = end - start;
    e->type = E820_RAM;
}

/* Copy the setup header out of the image and check that we can boot it */
static void read_setup_header(struct setup_header *hdr, const uint8_t *image,
                              size_t size, const char *path)
{
    if (size < SETUP_HDR_OFFSET + sizeof(*hdr))
        fail(path, "too small to be a bzImage");

    /* The header length is encoded in the jump instruction at 0x200 */
    size_t len = 0x202u + image[0x201] - SETUP_HDR_OFFSET;
    if (len > sizeof(*hdr))
        len = sizeof(*hdr);
    memset(hdr, 0, sizeof(*hdr));
    memcpy(hdr, image + SETUP_HDR_OFFSET, len);

    if (hdr->boot_flag != 0xaa55 || hdr->header != HDR_MAGIC)
        fail(path, "not a bzImage");
    if (hdr->version < 0x020c || !(hdr->xloadflags & XLF_KERNEL_64))
        fail(path, "no 64-bit entry point");
}

uint64_t linux_load(uint8_t *mem, size_t mem_size, const char *kernel_path,
                    const char *initrd_path, const char *cmdline)
{
    size_t image_size, initrd_size;
    uint8_t *image  = read_file(kernel_path, &image_size);
    uint8_t *initrd = read_file(initrd_path, &initrd_size);

    struct boot_params *bp = (struct boot_params *)(mem + BOOT_PARAMS_ADDR);
    memset(bp, 0, sizeof(*bp));
    read_setup_header(&bp->hdr, image, image_size, kernel_path);

    size_t setup_size = ((bp->hdr.setup_sects ? bp->hdr.setup_sects : 4) + 1) * 512u;
    if (setup_size >= image_size)
        fail(kernel_path, "truncated");
    size_t kernel_size = image_size - setup_size;

    /* The kernel decompresses itself in place and needs init_size bytes for it.
     * Put the initramfs at the very top of RAM, out of its way. */
    uint64_t kernel_addr = bp->hdr.pref_address;
    uint64_t kernel_room = bp->hdr.init_size > kernel_size ? bp->hdr.init_size : kernel_size;
    if (initrd_size > mem_size)
        fail(initrd_path, "does not fit in guest RAM");
    uint64_t initrd_addr = (mem_size - initrd_size) & ~0xfffull;
    if (kernel_addr < HIGH_RAM_START || kernel_addr > initrd_addr ||
        kernel_room > initrd_addr - kernel_addr)
        fail(kernel_path, "kernel and initramfs do not fit in guest RAM");

    size_t cmdline_len = strlen(cmdline);
    if (cmdline_len >= CMDLINE_MAX || cmdline_len > bp->hdr.cmdline_size)
        fail(kernel_path, "command line too long");

    memcpy(mem + kernel_addr, image + setup_size, kernel_size);
    memcpy(mem + initrd_addr, initrd, initrd_size);
    memcpy(mem + CMDLINE_ADDR, cmdline, cmdline_len + 1);
    free(image);
    free(initrd);

    bp->hdr.type_of_loader = LOADER_UNKNOWN;
    bp->hdr.cmd_line_ptr   = CMDLINE_ADDR;
    bp->hdr.ramdisk_image  = (uint32_t)initrd_addr;
    bp->hdr.ramdisk_size   = (uint32_t)initrd_size;

    /* Memory map, normally obtained from the BIOS with int 0x15, eax=0xe820 */
    add_e820(bp, 0, LOW_RAM_END);
    add_e820(bp, HIGH_RAM_START, mem_size);

    printf("[vmm] kernel %zu KiB at 0x%llx, initramfs %zu KiB at 0x%llx\n",
           kernel_size / 1024, (unsigned long long)kernel_addr,
           initrd_size / 1024, (unsigned long long)initrd_addr);
    fflush(stdout);
    return kernel_addr + ENTRY64_OFFSET;
}
