; Bare-metal QEMU oracle. Identity map the first 2 MiB and enter long mode.
bits 16
org 0x7c00
    cli
    cld
    xor ax, ax
    mov ds, ax
    mov es, ax
%ifdef HANDOFF
    ; Sector two holds the routine. DL is the BIOS boot drive.
    mov ss, ax
    mov sp, 0x5000
    mov bx, 0x7e00
%ifdef DISPATCH
    mov ax, 0x0206 ; schedule, handoff code and four sectors of guest functions
%else
    mov ax, 0x0202
%endif
    mov cx, 2
    xor dh, dh
    int 0x13
    jc $
    xor ax, ax
    cli
    cld
%endif
    mov di, 0x1000
    mov cx, 0x1800
    rep stosw
    mov word [0x1000], 0x2003
    mov word [0x2000], 0x3003
    mov word [0x3000], 0x83
    lgdt [gdtr]
    mov eax, 0x620 ; PAE, OSFXSR, OSXMMEXCPT
    mov cr4, eax
    mov eax, 0x1000
    mov cr3, eax
    mov ecx, 0xc0000080
    rdmsr
    or eax, 0x100
    wrmsr
    mov eax, cr0
    and eax, ~12 ; clear EM and TS
    or eax, 0x80000001
    mov cr0, eax
    jmp 8:long_mode
gdt:
    dq 0, 0x00af9a000000ffff, 0x00cf92000000ffff
gdtr:
    dw 23
    dd gdt

bits 64
long_mode:
    mov ax, 16
    mov ss, ax
%ifdef HANDOFF
    jmp handoff_entry
%else
    mov rsp, 0x6000 ; save registers immediately below test RAM
    mov edi, 6
again:
    mov ecx, 256
.fill:
    dec ecx
    mov [rcx+0x6000], cl
    jnz .fill
    mov al, 'T'
    out 0xe9, al
    mov esi, initial
    mov rax, [rsi]
    mov rcx, [rsi+8]
    mov rdx, [rsi+16]
    mov rbx, [rsi+24]
    mov r8, [rsi+32]
    mov r9, [rsi+40]
    movdqu xmm0, [rsi+48]
    movdqu xmm1, [rsi+64]
    movdqu xmm2, [rsi+80]
    incbin "loop.bin"
    dec edi
    jnz again
    sub rsp, 48
    movdqu [rsp], xmm0
    movdqu [rsp+16], xmm1
    movdqu [rsp+32], xmm2
    push r9
    push r8
    push rbx
    push rdx
    push rcx
    push rax
    mov al, 'T'
    out 0xe9, al
    mov rsi, rsp
    mov ecx, 96+256
report:
    lodsb
    out 0xe9, al
    loop report
    mov al, 0x10
    out 0xf4, al
    hlt
initial: incbin "initial.bin"
%endif
times 510-($-$$) db 0
dw 0xaa55
%ifdef HANDOFF
%ifdef MANDELBROT
; No dynamic code required.
%elifdef DYNAMIC
; The caller sees only the resident entry addresses and lengths.
functions:
%assign slot 0
%rep 4
    dq images + slot * 256
    db LEN%[slot]
%assign slot slot+1
%endrep
%elifdef DISPATCH
%ifdef RETRY
%define last_row 0x6418
%endif
schedule: incbin "schedule.bin"
schedule_end:
%ifdef REUSE
; This fixture copies from immutable images. Only an identical PC,
; source offset and length can reuse the previous publication.
publish_code:
    movzx ecx, byte [r12+10]
%ifdef RETRY
    ; A retry revisits the current immutable row, including at wrap.
    cmp r12, [abs last_row]
    je .reuse
    mov [abs last_row], r12
%endif
    cmp r12, schedule
    je .publish
    cmp r13, [r12-12]
    jne .publish
    mov ax, [r12+8]
    cmp ax, [r12-4]
    jne .publish
    cmp cl, [r12-2]
    jne .publish
.reuse:
    xor al, al
    out dx, al
    ret
.publish:
    mov al, cl
    out dx, al
    mov rsi, r13
    jmp send
%endif
%ifdef TABLE
init_table:
    default abs
%ifdef SOAK
    mov r15d, SOAK
    xor r14d, r14d
%endif
%ifdef BATCH
    jmp init_batch
%else
    mov qword [0x6000], 0x9010
    mov qword [0x6008], 0x9020
    mov qword [0x6010], 0x90f0
    mov qword [0x6100], 0x9010 ; valid guest slot just outside the JIT window
%endif
    ret
%endif
%else
routine:
    incbin "loop.bin"
routine_end:
    jmp resume
%endif
times 1024-($-$$) db 0
%ifdef MANDELBROT
%include "mandelbrot.asm"
%else
handoff_entry:
%ifdef TIMED
%include "timed.asm"
%else
%include "handoff.asm"
%endif
%endif
times 1536-($-$$) db 0
%ifdef DISPATCH
images: incbin "images.bin"
%ifdef SOAK
%include "soak.asm"
%endif
times 3584-($-$$) db 0
%endif
%endif
