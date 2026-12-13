; SPDX-License-Identifier: GPL-2.0-or-later
; Run in real mode with interrupts masked. Each #GP skips the MWAIT
; and records its extension bit in the exit status.
bits 16
org 0x7c00
    cli
    xor ax, ax
    mov ds, ax
    mov ss, ax
    mov sp, 0x7c00
    mov word [13*4], fault
    mov word [13*4+2], ax
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor eax, eax
    monitor
    mov bl, 1
    mwait
    mov bl, 2
    mov cl, 1
    mwait
    mov bl, 4
    mov cl, 2
    mwait
    mov al, bh
    out 0xf4, al
    hlt
fault:
    mov bp, sp
    add word [bp], 3
    or bh, bl
    iret
times 510-($-$$) db 0
dw 0xaa55
