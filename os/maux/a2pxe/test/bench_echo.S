; prints the A, X and Y it was entered with as "A=xx X=xx Y=xx", returns A+1
COUT = $FDED
        .section .text.start,"ax",@progbits
        .globl  start
start:  sta     $2110
        stx     $2111
        sty     $2112
        ldx     #0
mk:     lda     lbl,x
        beq     vals
        jsr     COUT
        inx
        bne     mk
vals:   lda     $2110
        jsr     hex
        lda     #' ' | $80
        jsr     COUT
        lda     #'X' | $80
        jsr     COUT
        lda     #'=' | $80
        jsr     COUT
        lda     $2111
        jsr     hex
        lda     #' ' | $80
        jsr     COUT
        lda     #'Y' | $80
        jsr     COUT
        lda     #'=' | $80
        jsr     COUT
        lda     $2112
        jsr     hex
        lda     $2110
        clc
        adc     #1
        ldx     $2111
        ldy     $2112
        rts
lbl:    .byte   'A' | $80, '=' | $80, 0
hex:    pha
        lsr
        lsr
        lsr
        lsr
        jsr     nib
        pla
        and     #$0F
nib:    cmp     #10
        bcc     dig
        adc     #6
dig:    adc     #'0'
        ora     #$80
        jmp     COUT
