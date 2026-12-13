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
packet:
    ; PAINT_MULTI, 640x480 BGRA, one 5x4 rectangle. Then wait and fence.
    dd 0xc0069a00, 0x02f036da, (40<<22)|(fb>>10), 0, (640<<16)|480
    dd 0xff1a334d, (2<<16)|3, (5<<16)|4
    dd 0xc0002600, 0x11111111
    ; R300 passthrough from tests/r300-test.h. Draw a red triangle
    ; into the same BGRA surface, with an asymmetric diagonal.
%macro reg 2
    dd (%1)>>2, %2
%endmacro
    reg 0x43e0, 1440|(1440<<13)
    reg 0x43e4, 1503|(1503<<13)
    reg 0x2140, 1<<8
    reg 0x20b4, 4
    reg 0x2150, 3|(1<<13)
    reg 0x21e0, 0xf688
    reg 0x2090, 1
    reg 0x4600, 0
    reg 0x4604, 0
    reg 0x4608, 0
    reg 0x4610, 0
    reg 0x4614, 0
    reg 0x4618, 0
    reg 0x461c, 0x400000
    reg 0x4620, 0
    reg 0x46c0, (7<<26)|32
    reg 0x47c0, (1<<24)|32
    reg 0x48c0, (21<<7)|(20<<14)
    reg 0x49c0, 9|(17<<7)|(16<<14)
    reg 0x4c00, 0x3f0000
    reg 0x4c0c, 0x3f0000
    reg 0x4e0c, 15
    reg 0x4e28, fb
    reg 0x4e38, (6<<21)|640
    dd 0xc00c3500, 4|(3<<4)|(3<<16)
    dd 16.0, 16.0, 0.0, 1.0
    dd 48.0, 16.0, 0.0, 1.0
    dd 16.0, 47.0, 0.0, 1.0
    ; Overlay a quarter-opacity blue triangle, preserving destination alpha.
    reg 0x4c00, 0
    reg 0x4c08, 0x3f0000
    reg 0x4c0c, 0x3d0000
    reg 0x4e0c, 7
    reg 0x4e04, (39<<24)|(38<<16)|1
    dd 0xc00c3500, 4|(3<<4)|(3<<16)
    dd 20.0, 20.0, 0.0, 1.0
    dd 36.0, 20.0, 0.0, 1.0
    dd 20.0, 35.0, 0.0, 1.0
    dd 0x15e0>>2, 0x1234abcd
end_packet:
times 1024-($-$$) db 0
