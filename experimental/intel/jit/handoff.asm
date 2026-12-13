; Included by guest.asm after long mode entry. This fixture cooperates with
; the host over COM1. The real installer and installed guest are never used.
default abs
%ifdef RETRY
%define pending 0x6411
%define retry_window 0x6412
%define empty_runs 0x6413
%endif
%ifdef STACK
%define frame 0x5f70
%define frame_size 400
%define response_reg r10d
%else
%define response_reg ebp
%define frame 0x5f78
%define frame_size 392
%endif
    mov esp, 0x5000
    mov dx, 0x3fb
    mov al, 3
    out dx, al
    mov edx, 0x3f8
%ifdef PROBE
    jmp probe
%endif
    ; Guest constructs the input including RAM distinct from the benchmark.
    mov ecx, frame_size
.seed:
    mov eax, ecx
    xor al, 0x5a
    mov [frame+rcx-1], al
    loop .seed
    mov qword [frame], 2
    mov qword [frame+32], 0x6000
%ifdef REDUCE
    mov qword [frame+64], 0x6000
%elifdef FOLD
    mov qword [frame+40], 0x6000
%elifdef LARGE_STEP
    mov rax, 0xf000000000000011
    mov [frame+40], rax
%else
    mov qword [frame+40], 17
%endif
    mov qword [frame+48], 31
    mov qword [0x6100], 123 ; valid guest RAM outside JIT window
%ifdef DYNAMIC
    ; The four images stay fixed until reset. Publish each once.
    mov al, 4
    out dx, al
    mov r12d, functions
.publish:
    mov rsi, r12
    mov ecx, 9
    call send
    mov rsi, [r12]
    movzx ecx, byte [r12+8]
    call send
    add r12, 9
    cmp r12, functions+36
    jne .publish
    mov r14, SEED
    mov r15d, ROUNDS
%elifdef DISPATCH
    mov r12d, schedule
%ifdef STACK
    ; Mirror the outer CALL slot on the native path before taking the frame.
    mov qword [0x60f8], stack_return
%ifdef CALLBACK
    ; Valid QEMU-only target outside the submitted image: LEA RAX,[RDI+9] / RET.
    mov dword [0x90f0], 0x09478d48
    mov byte [0x90f4], 0xc3
%ifdef TABLE
    call init_table
%endif
%endif
%endif
%else
    mov r10d, 4
%ifdef OPTIMIZED
    jmp request
%ifdef OVERRUN
counts: db 1,33,7,32
%else
counts: db 1,31,7,32
%endif
%endif
%endif
request:
%ifdef DYNAMIC
    ; R14 holds the previous rotated return value, also the next RDX.
    mov [frame+24], r14
    mov eax, r14d
    and eax, 3
    imul r12d, eax, 9
    add r12d, functions
    mov r13, [r12]
    mov eax, r14d
    shr eax, 2
    and eax, 31
    inc eax
    mov ecx, r14d
    and ecx, 0x380
    cmp ecx, 0x380
    jne .count
    mov eax, 33 ; exercise a load that only QEMU can complete
.count:
    mov [frame+56], rax
%elifdef DISPATCH
    ; Each row contains the destination PC, image offset, length and count.
    ; R12 and R13 are callee-saved and outside the translated register set.
    mov r13, [r12]
    mov rdi, r13
    movzx esi, word [r12+8]
    add esi, images
    movzx ecx, byte [r12+10]
    rep movsb
%ifndef BATCH
%ifdef STACK
%ifndef REDUCE
    mov rax, [frame+8]
    mov [frame+64], rax
%endif
%endif
    movzx eax, byte [r12+11]
%ifdef STACK
    mov [frame+16], rax
%ifdef CALLBACK
%ifdef TABLE
    mov [frame+24], rax
    mov eax, 0x6000
%else
    add rax, r13
%endif
%ifdef POINTER_SLOT
    mov [0x6000], rax
    mov eax, 0x6000
%endif
%endif
%endif
    mov [frame+56], rax
%endif
%elifdef OPTIMIZED
    movzx eax, byte [counts+r10-1]
    mov [frame+56], rax
%elifdef REDUCE
    mov qword [frame+56], 32
%elifdef FOLD
    mov qword [frame+16], 32
%else
    mov qword [frame+16], 37
%endif
%ifdef SHARED
    mfence
    mov al, 'M'
%else
    mov al, 'H'
%endif
    out dx, al
%ifdef DISPATCH
    mov rsi, r12
    mov ecx, 8
    call send
%ifdef BATCH
%ifdef RETRY
    mov al, [pending]
    test al, al
    jnz .width
    mov al, [r12+11]
    mov [pending], al
    mov byte [retry_window], 1
    mov byte [empty_runs], 0
.width:
%else
    mov al, [r12+11]
%endif
    out dx, al
%endif
%endif
%ifdef SHARED
    ; Frame transfer uses mapped RAM. COM1 still carries synchronization.
%elifdef SOAK
    call send_frame
%else
    mov esi, frame
    mov ecx, frame_size
    call send
%endif
%ifdef REUSE
    call publish_code
    times 9 nop ; keep stack_return identical to full publication
%elifndef DYNAMIC
%ifdef DISPATCH
    mov rsi, r13
    movzx ecx, byte [r12+10]
%else
    mov esi, routine
    mov ecx, routine_end-routine
%endif
    call send
%endif
%ifdef BATCH
    call read_batch
%else
    call receive
%endif
    movzx response_reg, al
    cmp al, 'Q'
    je restore
%ifdef SHARED
    cmp al, 'N'
    jne fail
    mfence
%elifdef SOAK
    call apply_reply
%else
    mov edi, frame
    mov ecx, frame_size
    cmp al, 'N'
    je .read
    cmp al, 'R'
    jne fail
    ; RAM at 0x6000 is already current for a registers-only reply.
    mov ecx, 0x6000-frame
.read:
    call receive
    stosb
    loop .read
%endif
restore:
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
%ifdef STACK
    pop rbp
%endif
    movdqu xmm0, [rsp]
    movdqu xmm1, [rsp+16]
    movdqu xmm2, [rsp+32]
    movdqu xmm3, [rsp+48]
    ; Select the continuation without disturbing guest arithmetic flags.
%ifdef BATCH
    jmp resume_batch
%else
    mov r11, rcx
    mov ecx, response_reg
    lea ecx, [rcx-'Q']
    jrcxz local_call
    mov rcx, r11
    jmp resume
local_call:
    mov rcx, r11
%ifdef STACK
    mov esp, 0x6100
    call r13
stack_return:
    mov esp, frame+80
    jmp resume
%elifdef DISPATCH
    call r13
    jmp resume
%elifdef LEAF
    call routine
    jmp resume
%else
    jmp routine
%endif
%endif
resume:
    pushfq
    pop r11
    ; Execute a QEMU-only continuation that consumes returned state.
%ifdef DYNAMIC
    mov r14, rax
%endif
%ifndef BATCH
    rol rax, 7
    xor rdx, [0x6000]
%endif
    movdqu [rsp], xmm0
    movdqu [rsp+16], xmm1
    movdqu [rsp+32], xmm2
    movdqu [rsp+48], xmm3
%ifdef STACK
    push rbp
%endif
    push rdi
    push rsi
    push r9
    push r8
    push rbx
    push rdx
    push rcx
    push rax
    push r11
    mov esp, 0x5000
    mov edx, 0x3f8
%ifdef SHARED
    ; Preserve the result independently of the next request.
    mov esi, frame
    mov edi, 0x7000
    mov ecx, frame_size/8
    rep movsq
    mfence
%endif
    mov eax, response_reg
    out dx, al
%ifdef SHARED
    ; Frame transfer uses mapped RAM. COM1 still carries synchronization.
%elifdef SOAK
    call send_frame
%else
    mov esi, frame
    mov ecx, frame_size
    call send
%endif
%ifdef DYNAMIC
    ; Feed the raw result back into RAM after reporting the continuation.
    mov rax, [frame+8]
    mov ecx, eax
    shr ecx, 10
    and ecx, 31
    mov [0x6000+rcx*8], r14
    mov r14, rax
    dec r15d
%elifdef SOAK
    call next_row
%elifdef DISPATCH
    add r12, 12
    cmp r12, schedule_end
%else
    dec r10d
%endif
    jnz request
    mov al, 0x10
    out 0xf4, al
fail:
    hlt
send:
    lodsb
    out dx, al
    loop send
    ret
receive:
    mov dx, 0x3fd
.poll:
    in al, dx
    test al, 1
    jz .poll
    mov dx, 0x3f8
    in al, dx
    ret
