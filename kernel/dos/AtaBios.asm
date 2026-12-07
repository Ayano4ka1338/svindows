; BIOS INT 13h PIO trace for the V86 I/O monitor. The C callback has
; already transferred the sector. This sequence exposes the corresponding
; task-file accesses to a VMM watching the BIOS disk controller.
bits 16
section .rodata
global DosIdeBiosIoStart, DosIdeBiosIoEnd

%define TASK_FILE 0x1c80
%define INT13_IRET 0x104d

DosIdeBiosIoStart:
    push ax
    push cx
    push dx

    mov dx, 0x1f7
    in al, dx
    dec dx
    mov al, [cs:TASK_FILE + 4]
    out dx, al

    mov dx, 0x1f2
    mov al, 1
    out dx, al
    inc dx
    mov al, [cs:TASK_FILE + 1]
    out dx, al
    inc dx
    mov al, [cs:TASK_FILE + 2]
    out dx, al
    inc dx
    mov al, [cs:TASK_FILE + 3]
    out dx, al

    mov dx, 0x1f7
    mov al, 0x20
    out dx, al
    mov dx, 0x3f6
    in al, dx
    mov dx, 0x1f7
    in al, dx

    mov dx, 0x1f0
    mov cx, 256
.read_sector:
    in ax, dx
    loop .read_sector

    pop dx
    pop cx
    pop ax
    push word INT13_IRET
    ret
DosIdeBiosIoEnd:

section .note.GNU-stack noalloc noexec nowrite progbits
