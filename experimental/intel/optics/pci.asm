; SPDX-License-Identifier: GPL-2.0-or-later
; PCI configuration mechanism 1, no calls into the host mailbox.
bits 16
org 0x7c00
%define gart 0x40000000
%define fb 0x8000
%ifdef X1600
%define card_id 0x71c51002
%define ring_pa 0x19000
%define fence_pa 0x2a000
%macro pcie_write 2
    mov dword [esi+0x30], %1
    mov dword [esi+0x34], %2
%endmacro
%else
%define card_id 0x4e441002
%define ring_pa 0x9000
%define fence_pa 0xa000
%endif
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7000
    sti
    mov bx, 0x7e00
%ifdef X1600
    mov ax, 0x0205
%else
    mov ax, 0x0203
%endif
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
    cmp eax, card_id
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
%ifdef RV_BOOT
    test dword [esi+0x7edc], 16
    jnz blank_irq
%endif
    test dword [esi+0x44], 1<<25
    jz fail
    mov dword [esi+0x44], 1<<25
irq_done:
    inc dword [irq_count]
    mov al, 0x20
    out 0xa0, al
    out 0x20, al
    pop eax
    iretd
irq_count: dd 0
%ifdef X1600
check_identity:
    mov bl, 'X'
    select 0x34
    in al, dx
    cmp al, 0x80
    jne fail
    select 0x80
    in al, dx
    cmp al, 0x10
    jne fail
    check [esi+8], 0
    mov dword [esi+8], 0x34
    check [esi+12], 0x71c5
    mov byte [esi+8], 0xb4
    mov dword [esi+12], 0
    cmp word [esi+12], 0x71c5
    jne fail
    mov dword [esi+8], 0
    check [esi+12], 0
    ret
%endif
times 510-($-$$) db 0
dw 0xaa55
mapped:
    check [esi+0xf00], card_id
%ifdef X1600
    call check_identity
%endif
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
%ifdef X1600
    ; ATI builds the GART before its first SURFACE_CNTL write.
    check [esi+0xb00], 0
%else
    mov dword [esi+0xb00], 0
%endif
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
    mov edi, ring_pa
    mov ecx, (end_packet-packet)/4
    rep movsd
    pop esi
    pop edi
    mov dword [fence_pa], 0
%ifdef X1600
    ; Adjacent BGRA texels in a 4 by 2 texture.
    mov byte [edi+0x920001], 0x80
    mov dword [edi+0x920004], 0x00123456
    mov dword [edi+0x920008], 0x00abcdef
    ; Driver-format PCIe PTEs in VRAM. Neither page is in the low DMA snapshot.
%ifdef RV_BOOT
    ; The ATI driver leaves per-page checks disabled (0x47) and uses
    ; a write-marked page as an indirect command buffer.
    mov dword [edi+0x3b80000], (ring_pa >> 8) | 4
%elifdef DENY_RING
    mov dword [edi+0x3b80000], (ring_pa >> 8) | 4
%else
    mov dword [edi+0x3b80000], (ring_pa >> 8) | 8
%endif
%ifdef DENY_EMPTY
    mov dword [edi+0x3b80004], 0
%elifdef RV_BOOT
    ; The readback target is address-only when page checks are off.
    mov dword [edi+0x3b80004], fence_pa >> 8
%elifdef DENY_ADDRESS
    mov dword [edi+0x3b80004], fence_pa >> 8
%elifdef DENY_FENCE
    mov dword [edi+0x3b80004], (fence_pa >> 8) | 8
%else
    mov dword [edi+0x3b80004], (fence_pa >> 8) | 4
%endif
    pcie_write 0x13, 0x3b80000
    pcie_write 0x14, gart
    pcie_write 0x16, gart+8192
%ifdef DENY_EMPTY
    %define DISABLE_PAGE_CHECKS
%endif
%ifdef RV_BOOT
    %define DISABLE_PAGE_CHECKS
%endif
%ifdef DISABLE_PAGE_CHECKS
    pcie_write 0x10, 0x147
    pcie_write 0x10, 0x47
%else
    pcie_write 0x10, 0x167
    pcie_write 0x10, 0x67
%endif
    mov dword [esi+0x30], 0x13
    check [esi+0x34], 0x3b80000
%else
    mov dword [0xb000], ring_pa
    mov dword [0xb004], fence_pa
    mov dword [esi+0xab0], 0xb000
    mov dword [esi+0x1dc], gart
    mov dword [esi+0x1e0], gart+8191
    mov dword [esi+0x1d0], 1
%endif
    mov dword [esi+0x774], gart+4096
    mov dword [esi+0x770], 1
    mov dword [esi+0x700], gart
    mov dword [esi+0x704], 9
    ; Memory decoding stays enabled while bus mastering is disabled.
    mov bl, 'M'
    mov ax, 2
    out dx, ax
    mov dword [esi+0x714], (end_packet-packet)/4
    check [fence_pa], 0
    check [esi+0x710], 0
    mov ax, 6
    out dx, ax
    mov bl, 'F'
    mov dword [esi+0x714], (end_packet-packet)/4
%ifdef POSTED
    ; A write to the doorbell can return before the device writes RAM.
    ; Poll ordinary guest memory only. No register access can force progress.
    mov ecx, 0x1000000
.posted:
    cmp dword [fence_pa], 0x1234abcd
    je .ready
    pause
    loop .posted
    jmp fail
.ready:
%endif
%ifdef POSTED_DENY
    mov eax, [esi+0x710]    ; order the denied submission before the diagnostic
%endif
    check [fence_pa], 0x1234abcd
    check [esi+0x710], (end_packet-packet)/4
    mov bl, 'C'
    check [edi+fb+4*(640*3+2)], 0xff1a334d
    check [edi+fb+4*(640*21+21)], 0xffbf0040
%ifdef X1600
    check [edi+fb+4*(640*51+51)], 0xff123456
    check [edi+fb+4*(640*51+5)], 0x40ffff00
    check [edi+fb+4*(640*51+26)], 0x00abcdef
    ; Append a different fence in the same physical ring page. The
    ; second doorbell must refetch guest bytes even with identical PTEs.
    mov bl, 'R'
    mov dword [ring_pa + end_packet-packet], 0x15e0>>2
    mov dword [ring_pa + end_packet-packet+4], 0x5678dcba
    mov dword [esi+0x714], (end_packet-packet)/4+2
%ifdef POSTED
    mov eax, [esi+0x710]    ; exercise the synchronous read barrier too
%endif
    check [fence_pa], 0x5678dcba
    check [esi+0x710], (end_packet-packet)/4+2
%endif
%ifdef RV_BOOT
    mov bl, 'P'
    check [esi+0x7af4], 0x10
    mov dword [esi+0x7af0], 0x11
    check [esi+0x7af4], 0x1f
    mov dword [esi+0x7af0], 1
    check [esi+0x7af4], 0x10
    ; Switch to the same linear framebuffer selected by our EFI driver.
    lea eax, [edi+fb]
    mov [esi+0x6110], eax
    mov dword [esi+0x6120], 1024
    mov dword [esi+0x6104], 2
    mov dword [esi+0x6100], 1
    mov dword [esi+0x6080], 1
    ; Flip away from the drawn surface, then composite a clipped cursor.
    lea eax, [edi+0x500000]
    mov [esi+0x6110], eax
%ifdef FULLSCREEN
    mov dword [esi+0x6104], 0x300002
%else
    mov dword [esi+0x6104], 0x100002
%endif
%ifdef PADDED
    ; Full-screen switch with padding at the end of each VRAM row.
    mov dword [esi+0x6134], 800
    mov dword [esi+0x6138], 600
    mov dword [esi+0x6120], 832
    mov dword [esi+0x6080], 1
    mov dword [edi+0x500000+4*800], 0xffff00ff
    mov dword [edi+0x500000+4*(832*599+799)], 0xff192aff
%else
    mov dword [edi+0x500000+4*(1024*767+1023)], 0xff192aff
%endif
    lea eax, [edi+0x400000]
    mov dword [eax], 0xffff0000
    mov dword [eax+4*(64+1)], 0x80008000
    mov dword [edi+0x500000], 0xff0000ff
    mov [esi+0x6408], eax
    mov dword [esi+0x6410], 0x3f003f
    mov dword [esi+0x6414], 0
    mov dword [esi+0x6418], 0x10001
    mov dword [esi+0x6400], 0x301
    mov bl, 'T'
    mov eax, [esi+0x60a4]
    mov ecx, 2000000
.frame:
    cmp [esi+0x60a4], eax
    jne .advanced
    loop .frame
    jmp fail
.advanced:
    mov bl, 'L'
    mov dword [irq_count], 0
    mov dword [esi+0x6540], 1
    mov ecx, 2000000
    sti
.blank:
    mov eax, [esi+0x60a4]
    cmp dword [irq_count], 0
    jne .done
    loop .blank
.done:
    cli
    check [irq_count], 1
    test dword [esi+0x7edc], 16
    jnz fail
%endif
    mov bl, 'K'
fail:
    mov al, bl
    out 0xe9, al
    hlt
%ifdef RV_BOOT
blank_irq:
    test dword [esi+0x44], 1
    jz fail
    mov dword [esi+0x6540], 0
    mov dword [esi+0x6534], 16
    jmp irq_done
%endif
align 64, db 0
%include "packet.inc"
%ifdef X1600
times 3072-($-$$) db 0
%else
times 2048-($-$$) db 0
%endif
