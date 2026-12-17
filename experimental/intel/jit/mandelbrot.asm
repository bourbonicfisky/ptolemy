; SPDX-License-Identifier: GPL-2.0-or-later
; SSE2 equivalent of guest-fp.c, timed by the host without a guest OS.
; PT_RASTER adds a bounded guest pixel store. PT_EXPORT appends the
; kernel location, length and literal offset for the native runner.
%ifndef PT_WIDTH
%define PT_WIDTH 256
%define PT_HEIGHT 160
%endif
bits 64
default rel
handoff_entry:
    mov rsp, 0x6000
    mov edi, 6
.pass:
    mov al, 'T'
    out 0xe9, al
.kernel:
%ifdef PT_RASTER
    mov edi, 0x10000
%endif
    mov eax, 2166136261
    xor ecx, ecx
.row:
    cvtsi2sd xmm0, ecx
    mulsd xmm0, [dy]
    subsd xmm0, [one]
    xor edx, edx
.pixel:
    cvtsi2sd xmm1, edx
    mulsd xmm1, [step_x]
    subsd xmm1, [two]
    movapd xmm2, xmm1
    movapd xmm3, xmm0
    mov esi, 1
.iter:
    movapd xmm4, xmm2
    mulsd xmm4, xmm2
    movapd xmm5, xmm3
    mulsd xmm5, xmm3
    movapd xmm6, xmm4
    addsd xmm6, xmm5
    ucomisd xmm6, [four]
    ja .next
    addsd xmm2, xmm2
    mulsd xmm3, xmm2
    addsd xmm3, xmm0
    subsd xmm4, xmm5
    addsd xmm4, xmm1
    movapd xmm2, xmm4
    inc esi
    cmp esi, 64
    jb .iter
.next:
%ifdef PT_RASTER
    mov [rdi], esi
    add edi, 4
%endif
    xor eax, esi
    imul eax, eax, 16777619
    inc edx
    cmp edx, PT_WIDTH
    jb .pixel
    inc ecx
    cmp ecx, PT_HEIGHT
    jb .row
.end:
    cmp eax, 0x0d8cfcb1
    jne .fail
    dec edi
    jnz .pass
    mov edx, eax
    mov al, 'T'
    out 0xe9, al
    mov eax, edx
%rep 4
    out 0xe9, al
    shr eax, 8
%endrep
    mov al, 0x10
    out 0xf4, al
    hlt
.fail:
    mov al, 1
    out 0xf4, al
    hlt
align 8
dy: dq 0.0125
step_x: dq 0.01171875
one: dq 1.0
two: dq 2.0
four: dq 4.0
%ifdef PT_EXPORT
dd handoff_entry.kernel - handoff_entry, handoff_entry.end - handoff_entry.kernel, dy - handoff_entry.kernel
%endif
