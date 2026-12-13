; Assemble each kernel separately. All loops execute inside the same
; x86 function on both engines. Carry the result into the next call.
bits 64
kernel:
%ifdef XORSHIFT
    xor ecx, ecx
    add ecx, 64
.next:
    mov rdx, rax
    shl rdx, 13
    xor rax, rdx
    mov rdx, rax
    shr rdx, 7
    xor rax, rdx
    mov rdx, rax
    shl rdx, 17
    xor rax, rdx
    dec ecx
    jnz .next
%elifdef QUARTER
    xor ecx, ecx
    add ecx, ROUNDS
.next:
    add eax, edx
    xor r9d, eax
    rol r9d, 16
    add r8d, r9d
    xor edx, r8d
    rol edx, 12
    add eax, edx
    xor r9d, eax
    rol r9d, 8
    add r8d, r9d
    xor edx, r8d
    rol edx, 7
    add ecx, -1
    jnz .next
%elifdef CRC32
    ; IEEE reflected CRC. Fold each little-endian word into the
    ; accumulator before processing its 64 bits. R8D holds the polynomial.
    mov rsi, rbx
    xor ecx, ecx
    add ecx, 16
.word:
    xor rax, [rsi]
    xor r9d, r9d
    add r9d, 64
.bit:
    mov edx, eax
    and edx, 1
    neg edx
    and edx, r8d
    shr rax, 1
    xor rax, rdx
    dec r9d
    jnz .bit
    add rsi, 8
    dec ecx
    jnz .word
%elifdef DOT
    mov rsi, rbx
    lea r9, [rbx+64]
    xor ecx, ecx
    add ecx, 8
.next:
    mov rax, [rsi]
    imul rax, [r9]
    add rsi, 8
    add rdx, rax
    add r9, 8
    dec ecx
    jnz .next
%elifdef VECTOR
    ; Four independent 32-bit running sums and sums of sums.
    mov rsi, rbx
    xor ecx, ecx
    add ecx, 8
.next:
    movdqu xmm2, [rsi]
    paddd xmm0, xmm2
    paddd xmm1, xmm0
    add rsi, 16
    dec ecx
    jnz .next
%else
    %error Unknown CPU workload
%endif
    ret

; Amortize harness overhead with a shared guest loop. EDI is reserved
; across every kernel. CRC uses fewer calls to stay under the edge budget.
times 256-($-$$) db 0x90
    xor edi, edi
    add edi, GROUP
.loop:
    call kernel
    dec edi
    jnz .loop
    ret
