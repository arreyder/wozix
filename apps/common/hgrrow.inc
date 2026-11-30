; hgr_row: A = row 0..191 -> rowptr = address of that row in hi-res page 2
; base = $4000 | (y&7)<<10 | ((y>>3)&7)<<7 | (y>>6)*40
; Caller defines zero-page word `rowptr`. Clobbers A; preserves X, Y.
hgr_row:
        pha
        and #$07
        asl a
        asl a
        ora #$40                ; page 2
        sta rowptr+1
        pla
        pha
        lsr a
        lsr a
        lsr a
        and #$07
        lsr a                   ; C = bit 0, A = bits 1-2
        ora rowptr+1
        sta rowptr+1
        lda #0
        ror a                   ; bit 0 -> bit 7
        sta rowptr
        pla
        and #$C0                ; y >> 6 selects +0 / +40 / +80
        beq @done
        cmp #$40
        beq @p40
        lda rowptr
        clc
        adc #80
        sta rowptr
        rts
@p40:   lda rowptr
        clc
        adc #40
        sta rowptr
@done:  rts
