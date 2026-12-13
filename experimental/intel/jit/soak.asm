; R15 counts passes over a fixed schedule. Keep all guest state and the
; host worker alive across wraps, including the previous return value.
next_row:
%ifdef RETRY
    ; ZF clear repeats the same row with its outstanding call count.
    cmp byte [pending], 0
    jne .done
%endif
    add r12, 12
    cmp r12, schedule_end
    jne .done
    mov r12d, schedule
    dec r15d
.done:
    ret

; Shadow tracks the last guest-to-host frame only. A native reply changes
; the live frame, never this shadow. QEMU fallback uses the same baseline.
%define shadow 0x6200
%define bitmask 0x6400
%define words_in_frame (frame_size/8)
send_frame:
%ifndef DELTA
    mov esi, frame
    mov ecx, frame_size
    jmp send
%else
    mov r8, (1 << words_in_frame)-1
    test r14b, 127                 ; full refresh every 64 calls
    jz .publish
    xor r8d, r8d
    xor r9d, r9d
.compare:
    mov rax, [frame+r9*8]
    cmp rax, [shadow+r9*8]
    je .same
    bts r8, r9
.same:
    inc r9d
    cmp r9d, words_in_frame
    jb .compare
.publish:
    inc r14d
    mov [bitmask], r8
    mov esi, bitmask
    mov ecx, 8
    call send
    xor r9d, r9d
.word:
    bt r8, r9
    jnc .skip
    lea rsi, [frame+r9*8]
    mov rax, [rsi]
    mov [shadow+r9*8], rax
    mov ecx, 8
    call send
.skip:
    inc r9d
    cmp r9d, words_in_frame
    jb .word
    ret
%endif

apply_reply:
    mov edi, frame
    mov ecx, frame_size
    cmp al, 'N'
    je read_bytes
    mov ecx, 0x6000-frame
    cmp al, 'R'
    je read_bytes
%ifdef DELTA
    cmp al, 'D'
    jne fail
    mov edi, bitmask
    mov ecx, 8
    call read_bytes
    mov r8, [bitmask]
    mov rax, r8
    shr rax, words_in_frame
    jnz fail
    xor r9d, r9d
.word:
    bt r8, r9
    jnc .skip
    lea rdi, [frame+r9*8]
    mov ecx, 8
    call read_bytes
.skip:
    inc r9d
    cmp r9d, words_in_frame
    jb .word
    ret
%else
    jmp fail
%endif
read_bytes:
    call receive
    stosb
    loop read_bytes
    ret

%ifdef PROBE
; Exercise the transport alone. Never load the test bytes into guest
; registers, flags or the instruction stream.
probe:
    xor r14d, r14d
    mov r15d, PROBE
.again:
    mov al, 'P'
    out dx, al
    call receive
    call apply_reply
    call send_frame
    mov esi, frame
    mov ecx, frame_size
    call send
    dec r15d
    jnz .again
    mov al, 0x10
    out 0xf4, al
    jmp fail
%endif

%ifdef BATCH
%include "batch.asm"
%endif
