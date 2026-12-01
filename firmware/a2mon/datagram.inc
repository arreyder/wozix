; A2MON datagram adapter. One owned buffer, one frame credit. The host
; supplies a nonzero transfer ID and exact sequential offsets. A new START
; replaces any abandoned buffer. Other commands leave its ownership alone.
PACKET_MTU = 576
PACKET_CHUNK = 192
        .macpack longbranch

.segment "CODE"
cmd_packet_put:
        lda rxbuf+2
        sec
        sbc #5
        jeq packet_bad
        cmp #PACKET_CHUNK+1
        jcs packet_bad
        sta packet_count
        lda rxbuf+3
        jeq packet_bad

        ; Check total length is 241–576 before accepting or copying.
        lda rxbuf+7
        cmp #>PACKET_MTU
        bcc @total_low
        jne packet_bad
        lda rxbuf+6
        cmp #<PACKET_MTU+1
        jcs packet_bad
        bcc @check_end
@total_low:
        bne @check_end
        lda rxbuf+6
        cmp #IP_MTU+1
        jcc packet_bad
@check_end:
        clc
        lda rxbuf+4
        adc packet_count
        sta packet_end
        lda rxbuf+5
        adc #0
        jcs packet_bad
        sta packet_end+1
        cmp rxbuf+7
        bcc @offset
        jne packet_bad
        lda packet_end
        cmp rxbuf+6
        beq @offset
        jcs packet_bad
@offset:
        lda rxbuf+4
        ora rxbuf+5
        beq @start
        ldx #1
        jsr packet_check
        jcs packet_bad
        lda rxbuf+6
        cmp packet_total
        jne packet_bad
        lda rxbuf+7
        cmp packet_total+1
        jne packet_bad
        beq @copy
@start: lda #1
        sta packet_phase
        lda rxbuf+3
        sta packet_id
        lda rxbuf+6
        sta packet_total
        lda rxbuf+7
        sta packet_total+1
@copy:  jsr packet_pointer
        ldy #0
@byte:  lda rxbuf+8,y
        sta (ip_ptr),y
        iny
        cpy packet_count
        bcc @byte
        lda packet_end
        sta packet_next
        cmp packet_total
        bne packet_continue
        lda packet_end+1
        sta packet_next+1
        cmp packet_total+1
        beq packet_complete
        bne packet_wait

packet_continue:
        lda packet_end+1
        sta packet_next+1
packet_wait:
        lda #IP_QUIET
        ldx #0
        ldy #0
        jmp packet_reply

packet_bad:
        lda #ST_BADLEN
        jmp reply

packet_complete:
        topinc net_rx, 2
        ldx #0
        jsr packet_add_bytes
        lda #<packet_buffer
        sta ip_ptr
        lda #>packet_buffer
        sta ip_ptr+1
        lda packet_total
        ldx packet_total+1
        jsr ipv4_packet::ipv4_datagram
        sta net_last
        beq @response
        pha
        jsr packet_release
        topinc net_drop, 2
        pla
        cmp #IP_HEADER_SUM
        beq @checksum
        cmp #IP_BODY_SUM
        bne @reject
@checksum:
        topinc net_crc, 2
@reject:
        ldx #0
        ldy #0
        jmp packet_reply
@response:
        topinc net_tx, 2
        lda packet_buffer+9
        cmp #1
        bne @udp
        topinc net_icmp, 2
        jmp @count
@udp:   topinc net_udp, 2
@count: ldx #net_tx_bytes-net_rx_bytes
        jsr packet_add_bytes
        lda #2
        sta packet_phase
        lda #0
        sta packet_next
        sta packet_next+1
        ldx packet_total
        ldy packet_total+1
packet_reply:
        sta txbuf+4
        stx txbuf+5
        sty txbuf+6
        lda #4
        sta tlen
        lda #ST_OK
        jmp reply

cmd_packet_get:
        lda rxbuf+2
        cmp #3
        jne packet_bad
        ldx #2
        jsr packet_check
        jcs packet_bad
        lda packet_total
        sec
        sbc packet_next
        tax
        lda packet_total+1
        sbc packet_next+1
        bne @full
        cpx #PACKET_CHUNK+1
        bcc @count
@full:  ldx #PACKET_CHUNK
@count: stx packet_count
        jsr packet_pointer
        ldy #0
@copy:  lda (ip_ptr),y
        sta txbuf+4,y
        iny
        cpy packet_count
        bcc @copy
        iny
        sty tlen
        lda packet_next
        clc
        adc packet_count
        sta packet_next
        bcc :+
        inc packet_next+1
:       cmp packet_total
        bne @more
        lda packet_next+1
        cmp packet_total+1
        bne @more
        jsr packet_release
@more:  lda #ST_OK
        jmp reply

packet_release:
        lda #0
        sta packet_phase
        sta packet_next
        sta packet_next+1
        sta packet_total
        sta packet_total+1
        rts

; Check ownership and expected offset. X is required phase, C set on error.
packet_check:
        cpx packet_phase
        bne @bad
        lda rxbuf+3
        cmp packet_id
        bne @bad
        lda rxbuf+4
        cmp packet_next
        bne @bad
        lda rxbuf+5
        cmp packet_next+1
        bne @bad
        clc
        rts
@bad:   sec
        rts

packet_pointer:
        lda rxbuf+4
        clc
        adc #<packet_buffer
        sta ip_ptr
        lda rxbuf+5
        adc #>packet_buffer
        sta ip_ptr+1
        rts

packet_add_bytes:
        lda packet_total
        clc
        adc net_rx_bytes,x
        sta net_rx_bytes,x
        lda packet_total+1
        adc net_rx_bytes+1,x
        sta net_rx_bytes+1,x
        bcc :+
        inc net_rx_bytes+2,x
        bne :+
        inc net_rx_bytes+3,x
:       rts

.segment "PACKET"
packet_buffer: .res PACKET_MTU
