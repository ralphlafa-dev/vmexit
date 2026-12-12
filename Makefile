CC      := gcc
CFLAGS  := -Wall -Wextra -O2 -g -pthread
NASM    := nasm
OBJDUMP := objdump -D -b binary --adjust-vma=0x1000

VMM     := build/vmm
SRCS    := src/vmm.c src/uart.c src/console.c src/linux_boot.c
HDRS    := src/uart.h src/console.h src/linux_boot.h
GUESTS  := build/hello16.bin build/hello32.bin build/hello64.bin build/uart64.bin build/irq64.bin

# Any x86-64 bzImage with a built-in 8250 serial console works
KERNEL  ?= /usr/lib/modules/$(shell uname -r)/vmlinuz
INITRD  := build/initramfs.cpio.gz

.PHONY: all run run16 run32 run64 uart irq linux disasm16 disasm32 disasm64 clean

all: $(VMM) $(GUESTS)

build:
	mkdir -p build

$(VMM): $(SRCS) $(HDRS) | build
	$(CC) $(CFLAGS) -o $@ $(SRCS)

build/%.bin: guest/%.asm guest/hypercall.inc | build
	$(NASM) -f bin -o $@ $<

run: run16 run32 run64

run16: all
	./$(VMM) real build/hello16.bin

run32: all
	./$(VMM) prot build/hello32.bin

run64: all
	./$(VMM) long build/hello64.bin

# Interactive: echo input in upper case, Ctrl-D quits.
# uart polls (uses a full CPU core), irq sleeps until an interrupt arrives.
uart: all
	./$(VMM) long build/uart64.bin

irq: all
	./$(VMM) long build/irq64.bin

# The initramfs holds a single file: our static init
$(INITRD): guest/init.c | build
	mkdir -p build/initramfs
	$(CC) -Wall -Wextra -O2 -static -o build/initramfs/init $<
	cd build/initramfs && echo init | cpio -o -H newc --quiet | gzip > ../$(notdir $@)

linux: $(VMM) $(INITRD)
	./$(VMM) linux $(KERNEL) $(INITRD)

# Inspect the guest binaries
disasm16: build/hello16.bin
	$(OBJDUMP) -m i8086 $<

disasm32: build/hello32.bin
	$(OBJDUMP) -m i386 $<

disasm64: build/hello64.bin
	$(OBJDUMP) -m i386:x86-64 $<

clean:
	rm -rf build
