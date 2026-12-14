; BIOS IRQ12 entry. The driver installed by INT 15h/C207h takes four
; words and returns with RETF. The BIOS removes the arguments.
bits 16
section .rodata
global DosPs2BiosIrqStart, DosPs2BiosIrqEnd
global DosPs2BiosEnableStart, DosPs2BiosEnableEnd

; Reserved BDA space shared with DosPs2Bios in Ps2.c.
%define HANDLER 0xac
%define COUNT   (HANDLER + 4)
%define PACKET  (HANDLER + 5)

DosPs2BiosIrqStart:
    pushad
    push ds
    push es
    push fs
    push gs

    in al, 0x64
    and al, 0x21
    cmp al, 0x21
    jne .eoi
    in al, 0x60
    mov bx, 0x40
    mov ds, bx
    mov bl, [COUNT]
    cmp bl, 3
    jb .check_sync
    xor bx, bx
.check_sync:
    test bl, bl
    jnz .store
    test al, 0x08
    jz .eoi
.store:
    mov [bx + PACKET], al
    inc bl
    mov [COUNT], bl
    cmp bl, 3
    jne .eoi
    mov byte [COUNT], 0
    mov ax, [HANDLER]
    or ax, [HANDLER + 2]
    jz .eoi

    xor ax, ax
    mov al, [PACKET]
    push ax
    mov al, [PACKET + 1]
    push ax
    mov al, [PACKET + 2]
    push ax
    push word 0
    call far [HANDLER]
    add sp, 8
.eoi:
    mov al, 0x20
    out 0xa0, al
    out 0x20, al
    pop gs
    pop fs
    pop es
    pop ds
    popad
    iret
DosPs2BiosIrqEnd:

; Let a V86 monitor observe the BIOS unmasking the cascade and IRQ12.
DosPs2BiosEnableStart:
    push ax
    in al, 0x21
    and al, 0xfb
    out 0x21, al
    in al, 0xa1
    and al, 0xef
    out 0xa1, al
    pop ax
    push word 0x1055               ; INT 15h IRET
    ret
DosPs2BiosEnableEnd:

section .note.GNU-stack noalloc noexec nowrite progbits
