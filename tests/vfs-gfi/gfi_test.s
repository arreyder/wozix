; tests/vfs-gfi/gfi_test.s -- A2-614 (N4) HOST check of GFI_BLOCKS under
; sim65 (65C02). Runs the exact macro VRES assembles over cases.inc and
; exits 0, or 1 + the index of the first failing case. Assemble with
; -D OLD=1 to run the pre-fix sequence instead (expected to fail).
        .setcpu "65C02"
        .export _main
.ifdef OLD
.macro GFI_BLOCKS mid, hi, dlo, dhi
        lda hi
        lsr a
        sta dhi
        lda mid
        ror a
        inc a
        sta dlo
.endmacro
.else
        .include "gfiblk.inc"
.endif
        .bss
vmid:   .res 1
vhi:    .res 1
dlo:    .res 1
dhi:    .res 1
        .code
_main:  ldy #0
lp:     cpy #tbl_end-tbl
        beq pass
        lda tbl,y
        sta vmid
        lda tbl+1,y
        sta vhi
        GFI_BLOCKS vmid, vhi, dlo, dhi
        lda dlo
        cmp tbl+2,y
        bne fail
        lda dhi
        cmp tbl+3,y
        bne fail
        iny
        iny
        iny
        iny
        bra lp
pass:   lda #0
        tax
        rts
fail:   tya
        lsr a
        lsr a
        inc a
        ldx #0
        rts
        .rodata
tbl:
        .include "cases.inc"
tbl_end:
