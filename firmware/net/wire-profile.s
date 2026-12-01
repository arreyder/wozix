; Drive production RX framing without wire waits, then transmit its response
; through the emulated SSC. This fixture runs only in MAME.
.setcpu "6502"
.segment "CODE"
        php
        sei
        cld
        ldx #$19
@save:  lda $06,x
        sta saved,x
        lda #0
        sta $06,x
        dex
        bpl @save
        lda #$0B
        sta $C0BA
        lda #$1E
        sta $C0BB
        lda $C0B8
        lda #1
        sta $037C
        ldx #0
@input:
        stx wire_offset
        lda request,x
        jsr FEED
        ldx wire_offset
        bcs @complete
        inx
        cpx #request_len
        bcc @input
        bcs @exit
@complete:
        cpx #request_len-1
        bne @exit
        lda #2
        sta $037C
        jsr FRAME
        lda #3
        sta $037C
        ldx #oklen-1
@report:
        lda ok,x
        sta $0300,x
        dex
        bpl @report
@exit:  ldx #$19
@load:  lda saved,x
        sta $06,x
        dex
        bpl @load
        plp
        rts
ok:     .byte "A2LB",2,0,0,1,"WIRE PROFILE"
oklen = *-ok
.segment "DATA"
saved:       .res $1A
wire_offset: .res 1
request:     .incbin "request.bin"
request_len = *-request
