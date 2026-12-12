; irq64.asm - Milestone 4 guest: timer and UART interrupts plus hypercalls
; Sleeps in hlt and does all of its work in response to interrupts.

bits 64
default rel
org 0x1000

%include "guest/hypercall.inc"

SEL_CODE  equ 0x08
IDT       equ 0x20000       ; free RAM, 256 entries of 16 bytes
COM1      equ 0x3f8
PIC1_CMD  equ 0x20
PIC1_DATA equ 0x21
PIC2_CMD  equ 0xa0
PIC2_DATA equ 0xa1
PIC_EOI   equ 0x20
PIT_CH0   equ 0x40
PIT_CMD   equ 0x43
VEC_BASE  equ 0x20          ; IRQ 0-15 become vectors 0x20-0x2f
HZ        equ 100
PIT_DIV   equ 1193182 / HZ
CTRL_D    equ 0x04

%macro outb 2               ; outb port, value
    mov dx, %1
    mov al, %2
    out dx, al
%endmacro

%macro set_gate 2           ; set_gate vector, handler
    mov edi, IDT + (%1) * 16
    lea rax, [%2]
    call write_gate
%endmacro

%macro write_msg 1          ; write_msg label, where label_len is its length
    mov ebx, %1
    mov ecx, %1_len
    hypercall HC_WRITE
%endmacro

start:
    set_gate VEC_BASE + 0, timer_isr
    set_gate VEC_BASE + 4, uart_isr
    set_gate VEC_BASE + 7, spurious_isr
    lidt [idtr]

    ; Remap the PICs: by default IRQ 0-7 collide with CPU exceptions 8-15
    outb PIC1_CMD, 0x11         ; ICW1: start init, expect ICW4
    outb PIC2_CMD, 0x11
    outb PIC1_DATA, VEC_BASE    ; ICW2: vector base
    outb PIC2_DATA, VEC_BASE + 8
    outb PIC1_DATA, 0x04        ; ICW3: PIC2 is wired to IRQ 2
    outb PIC2_DATA, 0x02
    outb PIC1_DATA, 0x01        ; ICW4: 8086 mode
    outb PIC2_DATA, 0x01
    outb PIC1_DATA, 0xee        ; unmask only IRQ 0 (timer) and IRQ 4 (COM1)
    outb PIC2_DATA, 0xff

    ; PIT channel 0: rate generator at 100 Hz
    outb PIT_CMD, 0x34
    outb PIT_CH0, PIT_DIV & 0xff
    outb PIT_CH0, PIT_DIV >> 8

    ; Timer demo: three messages, half a second apart
    mov r12d, 3
    mov r13d, HZ / 2            ; tick count to wait for
.tick:
    cli
    cmp [ticks], r13d
    jae .tick_done
    sti                         ; sti takes effect after the next instruction,
    hlt                         ; so no interrupt can slip in before hlt
    jmp .tick
.tick_done:
    sti
    write_msg msg_tick
    add r13d, HZ / 2
    dec r12d
    jnz .tick

    write_msg msg_ready

    outb COM1 + 3, 0x03         ; LCR: 8 data bits, no parity, 1 stop bit
    outb COM1 + 2, 0x07         ; FCR: enable and clear the FIFOs
    outb COM1 + 1, 0x09         ; IER: received data and modem status
    outb COM1 + 4, 0x0b         ; MCR: DTR + RTS + OUT2

.idle:
    cli
    cmp byte [quit], 0
    jne .bye
    sti
    hlt
    jmp .idle
.bye:
    write_msg msg_bye
    mov eax, [ticks]
    call print_dec
    write_msg msg_ticks
    vm_exit 0

; write_gate: store a 64-bit interrupt gate for handler rax at rdi
write_gate:
    mov [rdi], ax               ; offset 15:0
    mov word [rdi + 2], SEL_CODE
    mov word [rdi + 4], 0x8e00  ; present, ring 0, interrupt gate
    shr rax, 16
    mov [rdi + 6], ax           ; offset 31:16
    shr rax, 16
    mov [rdi + 8], eax          ; offset 63:32
    mov dword [rdi + 12], 0
    ret

timer_isr:
    push rax
    inc dword [ticks]
    mov al, PIC_EOI
    out PIC1_CMD, al
    pop rax
    iretq

uart_isr:
    push rax
    push rdx
.next:
    mov dx, COM1 + 2            ; IIR: why did the UART interrupt?
    in al, dx
    and al, 0x0f
    cmp al, 0x04                ; received data
    je .rx
    cmp al, 0x00                ; modem status changed
    je .modem
    mov al, PIC_EOI             ; nothing left
    out PIC1_CMD, al
    pop rdx
    pop rax
    iretq
.rx:
    mov dx, COM1
    in al, dx
    cmp al, CTRL_D
    je .quit
    cmp al, 'a'
    jb .send
    cmp al, 'z'
    ja .send
    sub al, 'a' - 'A'
.send:
    out dx, al                  ; the emulated transmitter is always ready
    jmp .next
.modem:
    mov dx, COM1 + 6            ; reading MSR acknowledges the interrupt
    in al, dx
    test al, 0x80               ; DCD
    jnz .next
.quit:
    mov byte [quit], 1
    jmp .next

; IRQ 7 is what the PIC reports when a request vanishes. It needs no EOI.
spurious_isr:
    iretq

; print_dec: write eax in decimal
print_dec:
    lea rdi, [dec_end]
    mov ebx, 10
.loop:
    xor edx, edx
    div ebx
    add dl, '0'
    dec rdi
    mov [rdi], dl
    test eax, eax
    jnz .loop
    mov ebx, edi
    mov ecx, dec_end
    sub ecx, edi
    hypercall HC_WRITE
    ret

idtr:
    dw 256 * 16 - 1
    dq IDT

ticks:   dd 0
quit:    db 0
dec_buf: times 10 db 0
dec_end:

msg_tick:      db "tick (0.5 s)", 10
msg_tick_len   equ $ - msg_tick
msg_ready:     db "Interrupts ready. Type something, Ctrl-D to quit.", 10
msg_ready_len  equ $ - msg_ready
msg_bye:       db 10, "Bye! The timer fired "
msg_bye_len    equ $ - msg_bye
msg_ticks:     db " times.", 10
msg_ticks_len  equ $ - msg_ticks
