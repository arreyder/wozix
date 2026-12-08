; maux_copy_tpl.s -- TEST-ONLY transcription of maux's page-1 copy
; primitives so the ProDOS-hosted MAME test can run the A2-568 placement
; exactly as it would run under maux. Source: maux-patched 7a1104d,
; src/kernel/entry2.s CPILC_SRC..CPILC_SRC_END (COPYIN_ENTRY, $0100) and
; CPOLC_SRC..CPOLC_SRC_END (COPYOUT_ENTRY, $0140), installed by
; INSTALL_COPY (entry2.s:197-206). Instruction-for-instruction the same;
; both are position independent (relative branches only). Per the A2-568
; proposal only COPYIN is copied to page 1; COPYOUT runs where it is.

        .setcpu "65SC02"
        .include "../vfsp1.inc"
        .export maux_copy_install

RAMRDMAIN  = $C002
RAMRDAUX   = $C003
RAMWRTMAIN = $C004
RAMWRTAUX  = $C005

        .segment "CODE"
maux_copy_install:              ; COPYIN only: COPYOUT runs in place
        ldx #cpi_end - cpi_src - 1  ; (the proposed maux layout change)
:       lda cpi_src,x
        sta COPYIN_ENTRY,x
        dex
        bpl :-
        rts

        .segment "RODATA"
cpi_src:                        ; COPYIN: aux (K_CPY_PROC) -> Main (K_CPY_MAIN)
        lda K_CPY_PROC+1
        cmp #$C0
        bcc @inrange
        cmp #$D0
        bcc @refuse_io
        lda #2
        sta K_CPY_ERR
        rts
@refuse_io:
        lda #1
        sta K_CPY_ERR
        rts
@inrange:
        lda K_CPY_LEN
        beq @emptyok
        ldy #0
        lsr a
        tax
        sta RAMRDAUX
        bcc @pairs
        lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
@pairs: txa
        beq @done
@lp:    lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
        lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
        dex
        bne @lp
@done:  sta RAMRDMAIN
        stz K_CPY_ERR
        rts
@emptyok:
        stz K_CPY_ERR
        rts
cpi_end:
.assert cpi_end - cpi_src <= 64, error, "COPYIN template exceeds its slot"

cpo_src:                        ; COPYOUT: Main (K_CPY_MAIN) -> aux (K_CPY_PROC)
COPYOUT_ENTRY:                  ; executed in place, from the flat image
        lda K_CPY_PROC+1
        cmp #$C0
        bcc @inrange
        cmp #$D0
        bcc @refuse_io
        lda #2
        sta K_CPY_ERR
        rts
@refuse_io:
        lda #1
        sta K_CPY_ERR
        rts
@inrange:
        lda K_CPY_LEN
        beq @emptyok
        ldy #0
        lsr a
        tax
        sta RAMWRTAUX
        bcc @pairs
        lda (K_CPY_MAIN),y
        sta (K_CPY_PROC),y
        iny
@pairs: txa
        beq @done
@lp:    lda (K_CPY_MAIN),y
        sta (K_CPY_PROC),y
        iny
        lda (K_CPY_MAIN),y
        sta (K_CPY_PROC),y
        iny
        dex
        bne @lp
@done:  sta RAMWRTMAIN
        stz K_CPY_ERR
        rts
@emptyok:
        stz K_CPY_ERR
        rts
cpo_end:
.assert cpo_end - cpo_src <= 64, error, "COPYOUT template exceeds its slot"
        .export cpi_src, cpi_end, cpo_src, cpo_end
