; prints 600 characters (more than a2bench keeps: 512), "0123456789" over and over; returns A = 1
COUT = $FDED
        .section .text.start,"ax",@progbits
        .globl  start
start:  lda     #0
        sta     $2120
        sta     $2121
again:  lda     $2120
        and     #7
        clc
        adc     #'0'
        ora     #$80
        jsr     COUT
        inc     $2120
        bne     nc
        inc     $2121
nc:     lda     $2120
        cmp     #<600
        bne     again
        lda     $2121
        cmp     #>600
        bne     again
        lda     #1
        rts
