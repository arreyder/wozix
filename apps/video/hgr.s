; HGR -- hi-res page 2 ($4000) colour bars: 8 bars x 5 bytes.
; Colour depends on byte parity (even/odd column) and the high (palette)
; bit, so each bar stores an even/odd byte pair.

        .setcpu "65SC02"   ; base CMOS: no Rockwell bit ops, no WAI/STP (NCR/GTE enhancement-kit 65C02s lack them)
        .include "../common/a2.inc"

        .zeropage
rowptr: .res 2
row:    .res 1

        .segment "CODE"
start:  ldx #0                  ; clear page 2? every byte is written below
        lda #0
        sta row
@row:   lda row
        jsr hgr_row
        ldy #0
@col:   tya                     ; bar = col / 5 -> pattern index (bar*2 + parity)
        ldx #0
@div:   cmp #5
        bcc @got
        sbc #5
        inx
        bra @div
@got:   txa
        asl a
        sta tmp
        tya
        and #1
        ora tmp
        tax
        lda pat,x
        sta (rowptr),y
        iny
        cpy #40
        bne @col
        inc row
        lda row
        cmp #192
        bne @row

        sta MIXCLR              ; full-screen hi-res page 2
        sta HIRES
        sta HISCR
        sta TXTCLR
        jsr mbox_done
        jsr wait_quit_text
        rts

wait_quit_text:
        sta KBDSTRB
@w:     lda KBD
        bpl @w
        sta TXTSET
        sta LOWSCR
        jmp wait_quit

        .include "../common/hgrrow.inc"
        .include "../common/progutil.inc"

        .segment "RODATA"
; even, odd byte for: black, green, violet, white, black(hi), orange, blue, white(hi)
pat:    .byte $00,$00, $2A,$55, $55,$2A, $7F,$7F
        .byte $80,$80, $AA,$D5, $D5,$AA, $FF,$FF
mbdata: .byte "A2LB", 2, 0, 0, 1, "HGR"
mbdata_len = * - mbdata

        .bss
tmp:    .res 1
