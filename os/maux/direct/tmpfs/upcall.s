        .section .text.tmpfs,"ax",@progbits
        .globl tmpfs_execute
tmpfs_execute:
        ; The page-one ROM dispatcher accepts only the four stock vectors.
        ; During early boot, leave path handling with Minix.
        bit $c012
        bmi 1f
        lda #1
        rts
1:
        ldx $f7
        phx
        ldx $f8
        phx
        ldx parms
        stx $f7
        ldx parms+1
        stx $f8
        ldx #58
        jsr $0148
        plx
        stx $f8
        plx
        stx $f7
        rts
