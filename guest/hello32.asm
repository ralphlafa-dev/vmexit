; hello32.asm - Milestone 2 guest: 32-bit protected mode, paging off
; The VMM has already built the GDT and set CR0.PE before the first instruction.

bits 32
org 0x1000

%include "guest/hypercall.inc"

SEL_CODE equ 0x08
SEL_DATA equ 0x10
COM1     equ 0x3f8

start:
    ; Reload every segment from the GDT in memory. A bad descriptor faults here.
    mov ax, SEL_DATA
    mov ds, ax
    mov es, ax
    mov ss, ax
    jmp SEL_CODE:.reloaded
.reloaded:
    mov esi, msg_hello
    call print

    mov esi, msg_cr0
    call print
    mov eax, cr0
    call print_hex

    ; Access memory above 1 MiB, out of reach for the real mode guest
    mov dword [0x100000], 0xcafebabe
    mov esi, msg_mem
    call print
    mov eax, [0x100000]
    call print_hex
    vm_exit 0

; print: write the NUL-terminated string at esi to COM1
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

; print_hex: write eax as 8 hex digits and a newline
print_hex:
    mov ebx, eax
    mov ecx, 8
    mov dx, COM1
.loop:
    rol ebx, 4              ; bring the next highest digit into the low 4 bits
    mov eax, ebx
    and eax, 0xf
    mov al, [digits + eax]
    out dx, al
    dec ecx
    jnz .loop
    mov al, 10
    out dx, al
    ret

digits:    db "0123456789abcdef"
msg_hello: db "Hello from protected mode!", 10, 0
msg_cr0:   db "  cr0        = 0x", 0
msg_mem:   db "  [0x100000] = 0x", 0
