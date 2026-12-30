; Profile production TCP without A2MON framing or serial waiting.
.setcpu "6502"
.segment "CODE"
        php
        sei
        cld
        ldx #$19
@save:  lda $06,x
        sta saved,x
        dex
        bpl @save
        jsr TCPINIT
        lda #<syn
        sta IPPTR
        lda #>syn
        sta IPPTR+1
        lda #1
        sta $037C
        lda #syn_len
        jsr IPV4PACKET
        tax
        lda #2
        sta $037C
        txa
        bne @restore
        lda syn+33
        cmp #$12
        bne @restore
        lda #<http
        sta IPPTR
        lda #>http
        sta IPPTR+1
        lda #3
        sta $037C
        lda #http_len
        jsr IPV4PACKET
        tax
        lda #4
        sta $037C
        txa
        bne @restore
        lda http+33
.ifdef STREAM_FIXTURE
        cmp #$18
        bne @restore
        lda http+3
        cmp #240
        bne @restore
        ldx #0
@check: txa
        cmp http+40,x
        bne @restore
        inx
        cpx #200
        bne @check
.else
        cmp #$19
        bne @restore
        lda http+40
        cmp #'H'
        bne @restore
.endif
        ldx #oklen-1
@report:
        lda ok,x
        sta $0300,x
        dex
        bpl @report
@restore:
        ldx #$19
@load:  lda saved,x
        sta $06,x
        dex
        bpl @load
        plp
        rts
ok:     .byte "A2LB",2,0,0,1,"TCP CORE PROFILE"
oklen = *-ok
.segment "DATA"
saved: .res $1A
syn:   .incbin "syn.bin"
syn_len = *-syn
        .res 240-syn_len
http:  .incbin "http.bin"
http_len = *-http
        .res 240-http_len
