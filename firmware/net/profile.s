; In-memory production IPv4 handler benchmark for stock NMOS MAME.
        .setcpu "6502"
MARK = $037C
MBOX = $0300
        .segment "CODE"

.macro measure packet, size, mark
        lda #<packet
        sta IPPTR
        lda #>packet
        sta IPPTR+1
        lda #mark
        sta MARK
        lda #size+28
        jsr IPV4PACKET
        tax
        lda #mark+1
        sta MARK
        txa
        beq :+
        jmp failed
:
        lda packet+20
        beq :+
        jmp failed
:
.endmacro

        php
        sei
        cld
        ldx #$19
@save:  lda $06,x
        sta saved,x
        dex
        bpl @save

        measure packet_empty, 0, 1
        measure packet_ping, 56, 3
        measure packet_odd, 211, 5
        measure packet_full, 212, 7

        ldx #oklen-1
@mbox:  lda ok,x
        sta MBOX,x
        dex
        bpl @mbox
failed:
        ldx #$19
@load:  lda saved,x
        sta $06,x
        dex
        bpl @load
        plp
        rts

ok:     .byte "A2LB",2,0,0,1,"IPV4 PROFILE"
oklen = *-ok

        .segment "DATA"
.macro echo body
        .local hsum, isum
hsum = $4500 + (28+body) + $1253 + $4000 + $2501 + 2*$0A4D + $0001 + $0002
isum = $0800 + $2E65 + (body & 1)*$FF00
        .byte $45,0,0,(28+body),$12,$53,$40,0,37,1
        .hibytes $FFFF-((hsum & $FFFF) + (hsum >> 16))
        .lobytes $FFFF-((hsum & $FFFF) + (hsum >> 16))
        .byte 10,77,0,1,10,77,0,2,8,0
        .hibytes $FFFF-((isum & $FFFF) + (isum >> 16))
        .lobytes $FFFF-((isum & $FFFF) + (isum >> 16))
        .byte $2E,$65,0,0
        .res body,$FF
.endmacro
packet_empty: echo 0
packet_ping:  echo 56
packet_odd:   echo 211
packet_full:  echo 212
saved:        .res $1A
