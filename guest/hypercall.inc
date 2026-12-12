; hypercall.inc - Hypercall interface, usable from 16, 32 and 64-bit code
;
; Call:    eax = number, ebx = arg 0, ecx = arg 1, then "in eax, dx" on HC_PORT
; Return:  eax (-1 on error)
; Keep in sync with the HC_ constants in src/vmm.c.

HC_PORT  equ 0x600
HC_EXIT  equ 1              ; ebx = exit status, does not return
HC_WRITE equ 2              ; ebx = physical address, ecx = length, returns length

%macro hypercall 1          ; hypercall number (clobbers dx)
    mov eax, %1
    mov dx, HC_PORT
    in eax, dx
%endmacro

%macro vm_exit 1            ; vm_exit status
    mov ebx, %1
    hypercall HC_EXIT
%endmacro
