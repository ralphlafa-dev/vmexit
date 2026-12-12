; uart64.asm - Milestone 3 guest: a polled 16550 driver in long mode
; Initializes COM1, runs a loopback self-test, then echoes input in upper case.

bits 64
default rel
org 0x1000

%include "guest/hypercall.inc"

COM1     equ 0x3f8
REG_DATA equ COM1 + 0
REG_IER  equ COM1 + 1
REG_FCR  equ COM1 + 2
REG_LCR  equ COM1 + 3
REG_MCR  equ COM1 + 4
REG_LSR  equ COM1 + 5
REG_MSR  equ COM1 + 6

LSR_DR   equ 0x01
LSR_THRE equ 0x20
MSR_DCD  equ 0x80
CTRL_D   equ 0x04

%macro outb 2               ; outb port, value
    mov dx, %1
    mov al, %2
    out dx, al
%endmacro

start:
    outb REG_IER, 0x00      ; no interrupts, polling only
    outb REG_LCR, 0x80      ; DLAB on: offsets 0 and 1 are the divisor
    outb REG_DATA, 0x01     ; divisor 1 = 115200 baud
    outb REG_IER, 0x00
    outb REG_LCR, 0x03      ; DLAB off, 8 data bits, no parity, 1 stop bit
    outb REG_FCR, 0x07      ; enable and clear the FIFOs

    ; Self-test: in loopback mode a sent byte must come straight back
    outb REG_MCR, 0x1e
    outb REG_DATA, 0xae
    call getc
    mov bl, al
    outb REG_MCR, 0x0f      ; loopback off, DTR + RTS + OUT1 + OUT2
    cmp bl, 0xae
    jne .test_failed

    lea rsi, [msg_ready]
    call print
.echo:
    call getc
    jc .bye                 ; line hung up
    cmp al, CTRL_D
    je .bye
    cmp al, 'a'
    jb .send
    cmp al, 'z'
    ja .send
    sub al, 'a' - 'A'
.send:
    call putc
    jmp .echo
.bye:
    lea rsi, [msg_bye]
    call print
    vm_exit 0
.test_failed:
    lea rsi, [msg_failed]
    call print
    vm_exit 1

; putc: wait until the transmitter is ready, then send al
putc:
    mov ah, al
    mov dx, REG_LSR
.wait:
    in al, dx
    test al, LSR_THRE
    jz .wait
    mov dx, REG_DATA
    mov al, ah
    out dx, al
    ret

; getc: wait for a byte and return it in al. CF is set if the line hung up.
getc:
    mov dx, REG_LSR
    in al, dx
    test al, LSR_DR
    jnz .ready
    mov dx, REG_MSR
    in al, dx
    test al, MSR_DCD
    jnz getc
    stc
    ret
.ready:
    mov dx, REG_DATA
    in al, dx
    clc
    ret

; print: write the NUL-terminated string at rsi
print:
    lodsb
    test al, al
    jz .done
    call putc
    jmp print
.done:
    ret

msg_ready:  db "UART ready. Type something, Ctrl-D to quit.", 10, 0
msg_bye:    db 10, "Bye!", 10, 0
msg_failed: db "UART loopback test failed", 10, 0
