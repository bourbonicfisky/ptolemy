; Execute the same resident images as the in-process harness. One warmup
; and five samples, with debug-port markers only between samples.
default abs
%define frame 0x5f70
    mov esi, images
    mov edi, 0x9000
    mov ecx, IMAGE_BYTES
    rep movsb
    mov r15d, 6
trial:
    mov al, 'T'
    out 0xe9, al
    mov esi, schedule
    mov edi, frame
    mov ecx, 50
    rep movsq
    mov esp, frame
    popfq
    pop rax
    pop rcx
    pop rdx
    pop rbx
    pop r8
    pop r9
    pop rsi
    pop rdi
    pop rbp
    movdqu xmm0, [rsp]
    movdqu xmm1, [rsp+16]
    movdqu xmm2, [rsp+32]
    movdqu xmm3, [rsp+48]
    mov esp, 0x6100
    mov r12d, TIMED
    jmp invoke
    ; Fixed outer continuation at 0x8080, mirrored in the native frame.
    times 1024+128-5-($-$$) db 0x90
invoke:
    call ENTRY
    mov r11, rcx
    lea r12, [r12-1]
    mov rcx, r12
    jrcxz finished
    mov rcx, r11
    jmp invoke
finished:
    mov esp, 0x5000
    mov rcx, r11
    pushfq
    pop r11
    dec r15d
    jnz trial
    mov r12, rax
    mov al, 'T'
    out 0xe9, al
    mov rax, r12
    mov esp, frame+80
    movdqu [rsp], xmm0
    movdqu [rsp+16], xmm1
    movdqu [rsp+32], xmm2
    movdqu [rsp+48], xmm3
    push rbp
    push rdi
    push rsi
    push r9
    push r8
    push rbx
    push rdx
    push rcx
    push rax
    push r11
    mov esi, frame
    mov ecx, 400
.report:
    lodsb
    out 0xe9, al
    loop .report
    mov al, 0x10
    out 0xf4, al
    hlt
