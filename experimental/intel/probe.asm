; Boot without an OS. Report the guest's view through QEMU's debug port.
bits 16
org 0x7c00
    cli
    xor ax, ax
    mov ss, ax
    mov sp, 0x7c00
    mov ds, ax
    cld
    mov eax, 1
    cpuid
    shr ebx, 16
    cmp bl, 2                       ; two logical CPUs in one package
    jne failed
    test ecx, (1 << 19) | (1 << 20) | (1 << 28) ; exclude SSE4.1, SSE4.2 and AVX
    jnz failed
    and ecx, (1 << 0) | (1 << 9)    ; SSE3 and SSSE3
    cmp ecx, (1 << 0) | (1 << 9)
    jne failed
    mov eax, 0x80000001
    cpuid
    bt edx, 29                      ; long mode supported
    jnc failed
    mov si, success
    mov bl, 0x10
    jmp report
failed:
    mov si, failure
    mov bl, 0x11
report:
    lodsb
    test al, al
    jz done
    out 0xe9, al
    jmp report
done:
    mov al, bl
    out 0xf4, al
    hlt
success db 'PASS: 2 logical CPUs, SSE3, SSSE3, long mode, no SSE4.1/SSE4.2/AVX', 10, 0
failure db 'FAIL: unexpected CPUID', 10, 0
times 510-($-$$) db 0
dw 0xaa55
