; bench_stub.S -- A2-944: the first bytes of a2bench.bin, what a2pxe enters at $4000 (X = slot * 16):
; copy the resident part (the image linked at BN_BASE, included below) up to BN_BASE and enter it, X
; untouched. Nothing here stays: $4000 and what follows are the test programs' as soon as it is gone.
; RESIDENT is the file (-DRESIDENT=path); BN_BASE comes from a2bench.h.
#include "a2bench.h"

        .section .text.stub,"ax",@progbits
        .globl  stub_start
stub_start:
        sei
        cld
        lda     #<res_start
        sta     $06
        lda     #>res_start
        sta     $07
        lda     #<BN_BASE
        sta     $08
        lda     #>BN_BASE
        sta     $09
        ldy     #0
        lda     #>(res_end - res_start)
        beq     tail
page:   lda     ($06),y
        sta     ($08),y
        iny
        bne     page
        inc     $07
        inc     $09
        dec     pages
        bne     page
tail:   cpy     #<(res_end - res_start)
        beq     done
        lda     ($06),y
        sta     ($08),y
        iny
        bne     tail
done:   jmp     BN_BASE

pages:  .byte   >(res_end - res_start)

res_start:
        .incbin RESIDENT
res_end:
