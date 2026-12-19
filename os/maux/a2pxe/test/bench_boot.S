; stands in for a2nbd.bin: a payload entered as a2pxe enters one. Leaves X (the slot * 16 it was given)
; and a mark where a harness can see them, then stops.
        .section .text.start,"ax",@progbits
        .globl  start
start:  stx     $0211
        lda     #$A5
        sta     $0210
spin:   jmp     spin
