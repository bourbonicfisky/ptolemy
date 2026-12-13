.text
.globl _start
_start:
    andq $-16, %rsp
    callq _main
    movl %eax, %edi
    callq _exit
    ud2
