# vmexit

A tiny KVM hypervisor in C, from a 16-bit hello world to booting Linux.

It talks to `/dev/kvm` directly and has no dependencies beyond libc and the
kernel headers. I wrote it to learn how virtualization works.

> **Warning:** This is a learning project. The VMM process is not sandboxed, so
> do not run guests you do not trust.

## Quick start

You need an x86-64 Linux host with access to `/dev/kvm`, plus GCC, Make and NASM.
`make linux` also needs `cpio` and a static libc. Tested on an Intel CPU only.

```sh
make run      # hello world in real, protected and long mode
make uart     # echo in upper case, polling the UART (Ctrl-D quits)
make irq      # the same echo, driven by interrupts, plus a timer demo
make linux    # boot Linux into a tiny shell (poweroff quits)
```

`make linux` boots the host's own kernel from `/usr/lib/modules/$(uname -r)/vmlinuz`.
If your distribution keeps it elsewhere, pass any x86-64 bzImage that has the 8250
serial console built in:

```sh
make linux KERNEL=/path/to/bzImage
```

## What is inside

| Path | Description |
|------|-------------|
| `src/vmm.c` | VM and vCPU setup, GDT and page tables, the `KVM_RUN` loop, hypercalls |
| `src/uart.c` | 16550 UART emulation with interrupts |
| `src/linux_boot.c` | bzImage loader for the Linux 64-bit boot protocol |
| `src/console.c` | Host terminal input and output |
| `guest/*.asm` | Bare-metal guests, one for each step |
| `guest/init.c` | PID 1 and shell of the Linux guest |

The interrupt controllers and the PIT timer are KVM's in-kernel versions.

## Limitations

One vCPU, and no disk, network, PCI or ACPI. Linux logs a few errors about the
missing hardware while booting, which is expected.

## License

MIT
