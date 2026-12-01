; MAME-only fixture, called from ROM BASIC with the A2TOP image at $7000.
; The symbols resolve to the actual production monitor routines.
        .setcpu "6502"

.ifndef PROFILE_FIELDS
PROFILE_FIELDS = 18
.endif
MARK = $037C
MBOX = $0300
        .segment "CODE"

        php
        sei
        cld
        ldx #$19
@save:  lda $06,x
        sta saved,x
        dex
        bpl @save

        lda #1
        sta MARK
        jsr CRCINIT
        ldx #0
@crc:   txa
        jsr CRCBYTE
        inx
        cpx #252
        bne @crc
        lda #2
        sta MARK
        lda $06
        cmp #$84
        bne @failed
        lda $07
        cmp #$B1
        bne @failed

        jsr TOPINIT
        lda #3
        sta MARK
        jsr TOPON
        bcs @failed
        lda #4
        sta MARK
        lda #PROFILE_FIELDS
        sta fields
        lda #5
        sta MARK
@tick:  jsr TOPTICK
        dec fields
        bne @tick
        lda #6
        sta MARK
        lda #7
        sta MARK
        jsr TOPOFF
        lda #8
        sta MARK

        ldx #0
@mbox:  lda ok,x
        sta MBOX,x
        inx
        cpx #oklen
        bne @mbox
@failed:
        ldx #$19
@load:  lda saved,x
        sta $06,x
        dex
        bpl @load
        plp
        rts

ok:     .byte "A2LB",2,0,0,1,"A2TOP PROFILE"
oklen = *-ok

        .segment "DATA"
saved:  .res $1A
fields: .res 1
