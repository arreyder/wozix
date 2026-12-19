; never returns: only a reset gets out
        .section .text.start,"ax",@progbits
        .globl  start
start:  inc     $2130
spin:   jmp     spin
