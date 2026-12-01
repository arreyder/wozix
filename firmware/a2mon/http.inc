; HTTP application for the optional A2MON TCP experiment. Snapshot these
; values once per response so retransmissions use identical bytes.
.segment "CODE"
.proc http_snapshot
        ldx #http_size-1
@copy:  lda http_template,x
        jsr http_put
        dex
        cpx #$FF
        bne @copy
        lda rate_state
.ifdef HIGHSPEED
        beq @base_rate
        lda rate_target
        cmp #HS_CTRL_9600
        beq @base_rate
        cmp #HS_CTRL_115200
        bne @fields
        ldx #http_baud-http_template+5
@fast:  lda hs_115200-(http_baud-http_template),x
        jsr http_put
        dex
        cpx #http_baud-http_template-1
        bne @fast
        jmp @fields
@base_rate:
        ldx #http_baud-http_template+5
.else
        cmp #2
        beq @fields
        ldx #http_baud-http_template+4
.endif
@baud:  lda http_slow-(http_baud-http_template),x
        jsr http_put
        dex
        cpx #http_baud-http_template-1
        bne @baud
@fields:
        ldx #http_rx-http_template
        lda net_rx+1
        jsr http_hex
        lda net_rx
        jsr http_hex
        inx
        lda net_tx+1
        jsr http_hex
        lda net_tx
        jsr http_hex
        ldx #http_time-http_template
        lda tcp_clock+1
        jsr http_hex
        lda tcp_clock
        jsr http_hex
        ldx #http_image-http_template
        lda #>(mon_end-start)
        jsr http_hex
        lda #<(mon_end-start)
        jsr http_hex
        ldx #http_entry-http_template
        lda #>start
        jsr http_hex
        lda #<start
        jmp http_hex
.endproc

.proc http_hex
        pha
        lsr a
        lsr a
        lsr a
        lsr a
        jsr http_digit
        pla
        and #$0F
        jmp http_digit
.endproc

.proc http_digit
        ora #'0'
        cmp #$3A
        bcc :+
        adc #6
:       jsr http_put
        inx
        rts
.endproc

.proc http_put
        ldy tcp_slot
        bne @second
        sta http_data,x
        rts
@second:
        sta http_data_second,x
        rts
.endproc

.proc http_payload_byte
        lda tcp_slot
        bne @second
        lda http_data,x
        rts
@second:
        lda http_data_second,x
        rts
.endproc

.segment "RODATA"
.ifdef HIGHSPEED
http_slow: .byte " 9600 "
.else
http_slow: .byte " 9600"
.endif
http_template:
        .byte "HTTP/1.0 200 OK",13,10,"Content-Type: text/plain",13,10,13,10
        .byte "Apple IIe NMOS 6502",13,10,"SSC baud: "
http_baud: .byte "19200"
.ifdef HIGHSPEED
        .byte " "
.endif
        .byte 13,10,"IPv4 RX/TX: "
http_rx:   .byte "0000/0000",13,10,"Uptime ticks (100ms hex): "
http_time: .byte "0000",13,10,"Image bytes (hex): "
http_image: .byte "0000",13,10,"Native entry: $"
http_entry: .byte "0000",13,10
http_size = *-http_template
.assert http_size <= 200, error, "HTTP response exceeds one TCP segment"
.segment "DATA"
http_data: .res http_size
http_data_second: .res http_size
