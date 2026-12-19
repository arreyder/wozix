; what a program may do to what a2bench keeps: fills the zero page $60-$9F and the stack page below
; $0140 with $EE, and sets the output vector to nonsense; returns A = $55
        .section .text.start,"ax",@progbits
        .globl  start
start:  lda     #$EE
        ldx     #$3F
zl:     sta     $60,x
        dex
        bpl     zl
        ldx     #$3F
pl:     sta     $0100,x
        dex
        bpl     pl
        lda     #$A5                    ; the output vector, to something that is not what it was
        sta     $36
        sta     $37
        lda     #$55
        rts
