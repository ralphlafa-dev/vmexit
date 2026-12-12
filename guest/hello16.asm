; hello16.asm - Milestone 1 guest: print a string to COM1 in real mode, then exit
; The VMM loads this binary at physical address 0x1000 and starts at CS=0, IP=0x1000.

bits 16
org 0x1000

%include "guest/hypercall.inc"

start:
    mov si, msg
    mov dx, 0x3f8           ; COM1 data port, trapped by the VMM as KVM_EXIT_IO
.loop:
    lodsb                   ; al = [ds:si++]  (DS base = 0)
    test al, al
    jz .done
    out dx, al
    jmp .loop
.done:
    vm_exit 0

msg: db "Hello from guest!", 10, 0
