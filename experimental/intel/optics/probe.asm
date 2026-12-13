; SPDX-License-Identifier: GPL-2.0-or-later
; BIOS test only. The shared mailbox stands in for a PCI BAR callback.
bits 16
org 0x7c00
%define box 0x5000
%define gart 0x40000000
%define fb 0x8000
%macro write 2
    mov ebx, %1
    mov eax, %2
    mov dl, 1
    call request
%endmacro
%macro check 3
    mov ebx, %1
    mov dl, %2
    call request
    cmp eax, %3
    jne fail
%endmacro
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7000
    cld
    ; Two physical pages behind the PCI GART, for ring and completion.
    mov dword [0x8000], 0x9000
    mov dword [0x8004], 0xa000
    mov dword [0xa000], 0
    ; Read the second sector directly into the first mapped page.
    mov bx, 0x9000
    mov ax, 0x0201
    mov cx, 2
    xor dh, dh
    sti
    int 0x13
    cli
    jc fail
    check 0xf00, 2, 0x4e441002
    write 0xb00, 0                 ; no PowerPC byte swap
    write 0xab0, 0x8000
    write 0x1dc, gart
    write 0x1e0, gart+8191
    write 0x1d0, 1
    write 0x774, gart+4096
    write 0x770, 1
    write 0x700, gart
    write 0x704, 9
    write 0x714, (end_packet-packet)/4
    cmp dword [0xa000], 0x1234abcd
    jne fail
    check 0x710, 2, (end_packet-packet)/4
    check fb+4*(640*3+2), 3, 0xff1a334d
    check fb+4*(640*3+1), 3, 0
    check fb+4*(640*18+18), 3, 0xffff0000
    check fb+4*(640*21+21), 3, 0xffbf0040
    mov dl, 4
    call request
    mov al, 16
    jmp done
fail:
    mov al, 17
done:
    out 0xf4, al
    hlt
request:
    mov [box+4], ebx
    mov [box+8], eax
    mov [box+12], dl
    mov eax, 0x50544f50
    xchg [box], eax
.wait:
    pause
    cmp dword [box], 0
    jne .wait
    mov eax, [box+8]
    ret
times 510-($-$$) db 0
dw 0xaa55
%include "packet.inc"
times 1024-($-$$) db 0
