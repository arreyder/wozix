; One IP datagram in the existing CRC-checked request/reply transaction.
; Only the monitor's receive frame is modified. Management replay, UART,
; dashboard, and exit handling remain outside the IPv4 core.
        .include "../net/ipv4.inc"
        .export ipv4_packet, ip_checksum
        .exportzp ip_ptr

        .segment "RODATA"
ip_address: .byte 10,77,0,2

        .segment "CODE"
cmd_ipv4:
        topinc net_rx, 2
        lda rxbuf+2
        clc
        adc net_rx_bytes
        sta net_rx_bytes
        bcc @input_counted
        topinc net_rx_bytes+1, 3
@input_counted:
        lda #<(rxbuf+3)
        sta ip_ptr
        lda #>(rxbuf+3)
        sta ip_ptr+1
        lda rxbuf+2
        jsr ipv4_packet
        sta net_last
        sta txbuf+4
        beq @send
        topinc net_drop, 2
        cmp #IP_HEADER_SUM
        beq @checksum
        cmp #IP_BODY_SUM
        bne @short
@checksum:
        topinc net_crc, 2
@short: lda #2
        sta tlen
        lda #ST_OK
        jmp reply
@send:  lda rxbuf+3+9
        cmp #1
        bne @udp
        topinc net_icmp, 2
        jmp @tx
@udp:   topinc net_udp, 2
@tx:
        topinc net_tx, 2
        lda rxbuf+2
        clc
        adc net_tx_bytes
        sta net_tx_bytes
        bcc @output_counted
        topinc net_tx_bytes+1, 3
@output_counted:
        ldx #0
@copy:  lda rxbuf+3,x
        sta txbuf+5,x
        inx
        cpx rxbuf+2
        bcc @copy
        inx
        inx
        stx tlen
        lda #ST_OK
        jmp reply

cmd_netstats:
        lda rxbuf+2
        bne @bad
        ldx #net_end-net_rx-1
@copy:  lda net_rx,x
        sta txbuf+4,x
        dex
        bpl @copy
        ldx #3
@ip:    lda ip_address,x
        sta txbuf+4+net_end-net_rx,x
        dex
        bpl @ip
        lda #net_end-net_rx+5
        sta tlen
        lda #ST_OK
        jmp reply
@bad:   lda #ST_BADLEN
        jmp reply
