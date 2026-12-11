; Run VGA BIOS port operations through the guest CPU so its V86 monitor
; can intercept them, as it would with BIOS code executing on a real PC.
bits 16
section .rodata
global DosVgaBiosIoStart, DosVgaBiosIoEnd

%define VGA_IO_DATA 0x1e00
%define INT10_IRET 0x1041

DosVgaBiosIoStart:
    push ax
    push dx
    push si
    mov si, VGA_IO_DATA
.next:
    mov dx, [cs:si]
    add si, 2
    test dx, dx
    jz .done
    mov al, [cs:si]
    inc si
    test dx, dx
    js .read
    out dx, al
    jmp .next
.read:
    and dx, 0x7fff
    in al, dx
    jmp .next
.done:
    pop si
    pop dx
    pop ax
    push word INT10_IRET
    ret
DosVgaBiosIoEnd:

section .note.GNU-stack noalloc noexec nowrite progbits
