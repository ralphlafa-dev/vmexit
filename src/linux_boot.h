#ifndef LINUX_BOOT_H
#define LINUX_BOOT_H

#include <stddef.h>
#include <stdint.h>

#define BOOT_PARAMS_ADDR 0x13000    /* the "zero page", passed to the kernel in rsi */

/* Selectors required by the 64-bit boot protocol */
#define LINUX_SEL_CODE   0x10
#define LINUX_SEL_DATA   0x18

/* Load a bzImage and an initramfs into guest memory and fill in boot_params.
 * Returns the guest physical address of the 64-bit entry point. */
uint64_t linux_load(uint8_t *mem, size_t mem_size, const char *kernel_path,
                    const char *initrd_path, const char *cmdline);

#endif
