; SPDX-License-Identifier: GPL-2.0-or-later
; PCI configuration mechanism 1, no calls into the host mailbox.
bits 16
org 0x7c00
%define gart 0x40000000
%define fb 0x8000
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7000
    sti
    mov bx, 0x7e00
    mov ax, 0x0202
    mov cx, 2
    xor dh, dh
    int 0x13
    cli
    jc disk_error
    lgdt [gdtr]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp 8:start
disk_error:
    mov al, 'D'
    out 0xe9, al
    hlt
align 8
gdt:
    dq 0, 0x00cf9a000000ffff, 0x00cf92000000ffff
gdtr:
    dw gdtr-gdt-1
    dd gdt

bits 32
%macro select 1
    mov eax, ebp
    or al, %1
    mov dx, 0xcf8
    out dx, eax
    mov dx, 0xcfc
%endmacro
%macro check 2
    cmp dword %1, %2
    jne fail
%endmacro
start:
    mov ax, 16
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, 0x7000
    cld
    mov ebp, 0x80000000
    mov bl, 'P'
.search:
    select 0
    in eax, dx
    cmp eax, 0x4e441002
    je .found
    add ebp, 0x800
    cmp ebp, 0x80010000
    jb .search
    jmp fail
.found:
    ; SeaBIOS assigned the addresses. Do not hard-code either BAR.
    mov bl, 'B'
    select 0x10
    in eax, dx
    and eax, -16
    jz fail
    mov edi, eax
    select 0x18
    in eax, dx
    and eax, -16
    jz fail
    mov esi, eax
    select 4
    mov ax, 6
    out dx, ax
    jmp mapped
; SeaBIOS leaves the slave PIC at vectors 70h through 77h.
; Install a 32-bit interrupt gate for the firmware's PCI interrupt line.
idtr:
    dw 0x7ff
    dd 0x2000
irq_setup:
    select 0x3c
    in al, dx
    sub al, 8
    cmp al, 7
    ja fail
    movzx ecx, al
    mov dword [0x2000+8*0x70+ecx*8], irq_handler + (8<<16)
    mov dword [0x2004+8*0x70+ecx*8], 0x8e00
    lidt [idtr]
    mov al, 0xfb
    out 0x21, al
    mov al, 1
    shl al, cl
    not al
    out 0xa1, al
    select 4
    ret
irq_handler:
    push eax
    test dword [esi+0x44], 1<<25
    jz fail
    mov dword [esi+0x44], 1<<25
    inc dword [irq_count]
    mov al, 0x20
    out 0xa0, al
    out 0x20, al
    pop eax
    iretd
irq_count: dd 0
times 510-($-$$) db 0
dw 0xaa55
mapped:
    check [esi+0xf00], 0x4e441002
    ; PCI config mirror must follow the actual firmware BAR assignments.
    mov eax, [esi+0xf10]
    and eax, -16
    cmp eax, edi
    jne fail
    cmp [esi+0xf18], esi
    jne fail
    mov bl, 'R'
    check [esi+0x710], 0
    check [esi+0x15e0], 0
    check [esi+0x108], 64<<20
    mov dword [esi+0xb00], 0
    mov bl, 'V'
    mov dword [edi+fb], 0x12345678
    check [edi+fb+(64<<20)], 0x12345678
    mov byte [edi+fb+1], 0xab
    mov word [edi+fb+2], 0xcdef
    check [edi+fb], 0xcdefab78
    mov dword [edi+fb], 0
    ; SW_INT_FIRE, observe PCI status and acknowledge.
    mov bl, 'I'
    call irq_setup
    mov dword [esi+0x40], 1<<25
    mov bh, 2
.fire:
    mov dword [irq_count], 0
    mov dword [esi+0x44], 1<<26
    in eax, dx
    test eax, 1<<19
    jz fail
    mov ecx, 1000000
    sti
.wait_irq:
    cmp dword [irq_count], 0
    jne .received
    loop .wait_irq
.received:
    cli
    check [irq_count], 1
    in eax, dx
    test eax, 1<<19
    jnz fail
    dec bh
    jnz .fire
    push edi
    push esi
    mov esi, packet
    mov edi, 0x9000
    mov ecx, (end_packet-packet)/4
    rep movsd
    pop esi
    pop edi
    mov dword [0x8000], 0x9000
    mov dword [0x8004], 0xa000
    mov dword [0xa000], 0
    mov dword [esi+0xab0], 0x8000
    mov dword [esi+0x1dc], gart
    mov dword [esi+0x1e0], gart+8191
    mov dword [esi+0x1d0], 1
    mov dword [esi+0x774], gart+4096
    mov dword [esi+0x770], 1
    mov dword [esi+0x700], gart
    mov dword [esi+0x704], 9
    ; Memory decoding stays enabled while bus mastering is disabled.
    mov bl, 'M'
    mov ax, 2
    out dx, ax
    mov dword [esi+0x714], (end_packet-packet)/4
    check [0xa000], 0
    check [esi+0x710], 0
    mov ax, 6
    out dx, ax
    mov bl, 'F'
    mov dword [esi+0x714], (end_packet-packet)/4
    check [0xa000], 0x1234abcd
    check [esi+0x710], (end_packet-packet)/4
    mov bl, 'C'
    check [edi+fb+4*(640*3+2)], 0xff1a334d
    check [edi+fb+4*(640*21+21)], 0xffbf0040
    mov bl, 'K'
fail:
    mov al, bl
    out 0xe9, al
    hlt
times 1024-($-$$) db 0
%include "packet.inc"
times 1536-($-$$) db 0
