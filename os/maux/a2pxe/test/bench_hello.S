; says hello through COUT ($FDED), as a program does; returns A = $2A, X = 7, Y = 9, carry set.
COUT = $FDED
        .section .text.start,"ax",@progbits
        .globl  start
start:  ldx     #0
more:   lda     msg,x
        beq     done
        ora     #$80                    ; Apple text has the high bit set
        jsr     COUT
        inx
        bne     more
done:   inc     $2100                   ; how many times it has run (the tests read this)
        ldx     #7
        ldy     #9
        lda     #$2A
        sec
        rts
msg:    .asciz  "HELLO FROM THE BENCH\r"
