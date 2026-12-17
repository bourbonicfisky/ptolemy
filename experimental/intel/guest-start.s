.text
.globl _start
_start:
    movl (%rsp), %edi
    leaq 8(%rsp), %rsi
    leaq 8(%rsi,%rdi,8), %rdx
    andq $-16, %rsp
    callq _main
    movl %eax, %edi
    callq _exit
    ud2
