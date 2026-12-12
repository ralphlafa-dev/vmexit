; hello64.asm - Milestone 2 guest: 64-bit long mode
; The VMM has already built the GDT and page tables and enabled paging.

bits 64
default rel
org 0x1000

%include "guest/hypercall.inc"

SEL_CODE equ 0x08
SEL_DATA equ 0x10
COM1     equ 0x3f8
MSR_EFER equ 0xc0000080

start:
    ; Reload every segment from the GDT in memory. A bad descriptor faults here.
    mov ax, SEL_DATA
    mov ds, ax
    mov es, ax
    mov ss, ax
    push SEL_CODE           ; no direct far jmp in 64-bit mode, so use a far return
    lea rax, [.reloaded]
    push rax
    retfq
.reloaded:
    lea rsi, [msg_hello]
    call print

    lea rsi, [msg_cr0]
    call print
    mov rax, cr0
    call print_hex

    lea rsi, [msg_cr3]
    call print
    mov rax, cr3
    call print_hex

    lea rsi, [msg_cr4]
    call print
    mov rax, cr4
    call print_hex

    lea rsi, [msg_efer]
    call print
    mov ecx, MSR_EFER
    rdmsr                   ; result in edx:eax
    shl rdx, 32
    or rax, rdx
    call print_hex

    ; A value that only fits in a 64-bit register
    lea rsi, [msg_r15]
    call print
    mov r15, 0x1122334455667788
    mov rax, r15
    call print_hex
    vm_exit 0

; print: write the NUL-terminated string at rsi to COM1
print:
    mov dx, COM1
.loop:
    lodsb
    test al, al
    jz .done
    out dx, al
    jmp .loop
.done:
    ret

; print_hex: write rax as 16 hex digits and a newline
print_hex:
    mov rbx, rax
    mov ecx, 16
    mov dx, COM1
    lea rdi, [digits]
.loop:
    rol rbx, 4              ; bring the next highest digit into the low 4 bits
    mov eax, ebx
    and eax, 0xf
    mov al, [rdi + rax]
    out dx, al
    dec ecx
    jnz .loop
    mov al, 10
    out dx, al
    ret

digits:    db "0123456789abcdef"
msg_hello: db "Hello from long mode!", 10, 0
msg_cr0:   db "  cr0  = 0x", 0
msg_cr3:   db "  cr3  = 0x", 0
msg_cr4:   db "  cr4  = 0x", 0
msg_efer:  db "  efer = 0x", 0
msg_r15:   db "  r15  = 0x", 0
