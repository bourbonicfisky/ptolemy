; The fixture calls one entry repeatedly. Each completed invocation
; prepares its own successor's arguments and returns with a balanced RSP.
%define remaining 0x6410
init_batch:
%ifdef RETRY
    mov qword [last_row], 0
    mov byte [pending], 0
%endif
    mov rax, [frame+8]
    mov [frame+64], rax
    mov qword [frame+24], 0
    mov qword [frame+56], 0x6000
    mov ecx, 16
.fill:
    mov eax, ecx
    and eax, 1
    shl eax, 4
    add eax, 0x9020
    mov [0x6000+rcx*8-8], rax
    loop .fill
    mov ecx, 4
.outside:
    mov qword [0x6100+rcx*8-8], 123
    loop .outside
    mov qword [0x6040+5*8], 0x90f0
    ret

; A zero prefix runs entirely in the guest. A partial prefix carries
; the last committed frame. Never replay its writes in QEMU.
read_batch:
    call receive
%ifdef RETRY
    mov cl, [pending]
%else
    mov cl, [r12+11]
%endif
    cmp al, cl
    ja fail
    sub cl, al
%ifdef RETRY
    ; Run just the first unfinished call locally. The next request
    ; starts with its result and can return to either native caller.
    mov byte [pending], 0
    cmp cl, 1
    jbe .ready
    dec cl
    mov [pending], cl
    mov cl, 1
.ready:
%endif
    mov [remaining], cl
    mov ch, al
    call receive
    cmp al, 'Q'
    je .local
    test ch, ch
    jz fail
    ret
.local:
    test ch, ch
    jnz fail
    ret

; LOOP and JRCXZ preserve flags across calls. Keep RCX in the scratch
; register only during the loop test, never across the guest call.
resume_batch:
    mov r11, rcx
    movzx ecx, byte [remaining]
    jrcxz batch_done
batch_call:
    mov [remaining], cl
    mov rcx, r11
%ifdef CHAIN
    ; Select from the previous RAX, including on the first fallback call.
    ; Save flags on the fixture stack outside the guest frame.
    mov esp, 0x5000
    pushfq
    mov r11d, eax
    shr r11d, 3
    and r11d, 1
    shl r11d, 6
    add r11, r13
    popfq
    mov esp, 0x6100
    call r11
%else
    mov esp, 0x6100
    call r13
%endif
stack_return:
    mov r11, rcx
    movzx ecx, byte [remaining]
    loop batch_call
batch_done:
    mov rcx, r11
    mov esp, frame+80
    jmp resume
