; Reversible NMOS ROM snapshot helper. CALL with A=0 for internal slot
; ROMs or A=1..7 for a slot page followed by its expansion window.
; Output begins at $A800. The A2MON client reads the resulting RAM.
        .setcpu "6502"
.ifndef SLOT
SLOT=3
.endif
        .assert SLOT >= 1 .and SLOT <= 7, error, "invalid SSC slot"
SSC_ROM = $C000+SLOT*$100
BUF = $A800
        .segment "CODE"

        cmp #8
        bcs @bad
        sta selected
        lda $C013              ; preserve caller's RAM mapping by requiring main
        ora $C014
        ora $C016
        ora $C012              ; require language-card ROM already visible
        bmi @bad
        lda $C015
        sta saved_intcx
        lda $C017
        sta saved_slot3
        bit $CFFF
        lda selected
        bne @slot
        sta $C007              ; internal $C100-$CFFF, no $C0xx reads
        lda #$C1
        ldy #>BUF
        ldx #15
        jsr pages
        jmp restore

@slot:  sta $C006              ; external slot ROMs, including slot 3
        sta $C00B
        ora #$C0
        ldy #>BUF
        ldx #1
        jsr pages              ; selects card's expansion, if it has one
        lda #$C8
        ldy #>(BUF+$100)
        ldx #7
        jsr pages
        ldy #0
@tail:  lda $CF00,y
        sta BUF+$800,y
        iny
        cpy #$FF               ; skip release switch $CFFF in expansion
        bne @tail
        jmp restore
@bad:   lda #1
        rts

; Copy X pages from A*256 to Y*256 without borrowing monitor zero page.
pages:
        sta @src+2
        sty @dst+2
        ldy #0
@src:   lda $C100,y
@dst:   sta BUF,y
        iny
        bne @src
        inc @src+2
        inc @dst+2
        dex
        bne @src
        rts

restore:
        bit $CFFF
        bit saved_slot3
        bmi @external
        sta $C00A
        jmp @system
@external:
        sta $C00B
@system:
        bit saved_intcx
        bmi @internal
        sta $C006
        ; Reselect the serial console's expansion ROM.
        lda SSC_ROM
        jmp @done
@internal:
        sta $C007
@done:  lda #0
        rts

        .segment "DATA"
selected: .byte 0
saved_intcx: .byte 0
saved_slot3: .byte 0
