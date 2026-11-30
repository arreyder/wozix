; DHGR -- 16-colour double hi-res bars on page 2 (main+aux $4000-$5FFF).
; Colour numbers follow the canonical DHGR order (Apple IIe Technical
; Reference; same as tohgr/bmp2dhr): the 4-bit colour's MSB is the LEFTMOST
; pixel of each aligned 4-pixel group. Verified against ii-pix's
; hardware-derived palette by a2test (backlog E7).
; Requires 80-column aux memory (RAMWorks / Extended 80-Column card) and an
; enhanced IIe (Rev B motherboard or later: Rev A boards cannot display
; DHGR).
;
; Byte interleave: screen bytes 4g..4g+3 come from aux[2g], main[2g],
; aux[2g+1], main[2g+1]. While RAMWRT selects aux ($C005), every write
; outside zero page/stack goes to aux, so loop state lives in zero page.

        .setcpu "65SC02"   ; base CMOS: no Rockwell bit ops, no WAI/STP (NCR/GTE enhancement-kit 65C02s lack them)
        .include "../common/a2.inc"

RAMWRTOFF = $C004
RAMWRTON  = $C005

        .zeropage
rowptr: .res 2
row:    .res 1
grp:    .res 1
cidx:   .res 1
b0:     .res 1
b1:     .res 1
b2:     .res 1
b3:     .res 1

        .segment "CODE"
start:  sta CLR80STORE          ; PAGE2 must select page 2, not aux
        stz row
@row:   lda row
        jsr hgr_row
        stz grp
@grp:   lda grp                 ; colour = grp*16/20 = (grp*4)/5
        asl a
        asl a
        ldx #0
@div:   cmp #5
        bcc @got
        sbc #5
        inx
        bra @div
@got:   txa
        asl a
        asl a                   ; *4 bytes per pattern
        tax
        lda pat,x
        sta b0
        lda pat+1,x
        sta b1
        lda pat+2,x
        sta b2
        lda pat+3,x
        sta b3
        lda grp
        asl a
        tay                     ; Y = 2g
        sta RAMWRTON
        lda b0
        sta (rowptr),y
        iny
        lda b2
        sta (rowptr),y
        sta RAMWRTOFF
        dey
        lda b1
        sta (rowptr),y
        iny
        lda b3
        sta (rowptr),y
        inc grp
        lda grp
        cmp #20
        bne @grp
        inc row
        lda row
        cmp #192
        beq @show
        jmp @row

@show:  sta TXTCLR
        sta MIXCLR
        sta HIRES
        sta SET80VID
        sta SETAN3              ; AN3 off -> DHGR
        sta HISCR
        jsr mbox_done
        sta KBDSTRB
@w:     lda KBD
        bpl @w
        sta CLRAN3
        sta CLR80VID
        sta TXTSET
        sta LOWSCR
        jmp wait_quit

        .include "../common/hgrrow.inc"
        .include "../common/progutil.inc"

        .segment "RODATA"
pat:    .byte $00,$00,$00,$00   ; color  0 black (aux0 main0 aux1 main1)
        .byte $08,$11,$22,$44   ; color  1 magenta
        .byte $44,$08,$11,$22   ; color  2 brown
        .byte $4C,$19,$33,$66   ; color  3 orange
        .byte $22,$44,$08,$11   ; color  4 dark green
        .byte $2A,$55,$2A,$55   ; color  5 grey 1
        .byte $66,$4C,$19,$33   ; color  6 green
        .byte $6E,$5D,$3B,$77   ; color  7 yellow
        .byte $11,$22,$44,$08   ; color  8 dark blue
        .byte $19,$33,$66,$4C   ; color  9 purple
        .byte $55,$2A,$55,$2A   ; color 10 grey 2
        .byte $5D,$3B,$77,$6E   ; color 11 pink
        .byte $33,$66,$4C,$19   ; color 12 medium blue
        .byte $3B,$77,$6E,$5D   ; color 13 light blue
        .byte $77,$6E,$5D,$3B   ; color 14 aqua
        .byte $7F,$7F,$7F,$7F   ; color 15 white
mbdata: .byte "A2LB", 2, 0, 0, 1, "DHGR"
mbdata_len = * - mbdata
