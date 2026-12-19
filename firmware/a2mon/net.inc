; One IP datagram in the existing CRC-checked request/reply transaction.
; Only the monitor's receive frame is modified. Management replay, UART,
; dashboard, and exit handling remain outside the IPv4 core.
        .include "../net/ipv4.inc"
.ifdef NATIVE_TCP
        .include "../net/tcp.inc"
        .include "http.inc"
.ifdef TCP_STREAM
        .include "../net/stream-bench.inc"
        .export tcp_bench_receive, tcp_bench_send, tcp_replay_byte, tcp_queue, tcp_load, tcp_save
.endif
        .export tcp_init, ip_tcp, tcp_checksum, tcp_sequenced, tcp_emit, tcp_elapsed, http_snapshot
.endif
        .export ipv4_packet, ip_checksum, ip_icmp, ip_udp, ip_reply_header, udp_checksum
        .export net_send, cmd_ipv4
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
        beq net_response
.ifdef NATIVE_TCP
        cmp #IP_QUIET
        beq net_short
.endif
        topinc net_drop, 2
        cmp #IP_HEADER_SUM
        beq @checksum
        cmp #IP_BODY_SUM
        bne net_short
@checksum:
        topinc net_crc, 2
net_short:
        lda #2
        sta tlen
        lda #ST_OK
        jmp reply
net_response:
        lda rxbuf+3+9
        cmp #1
        bne @udp
        topinc net_icmp, 2
        jmp net_send
@udp:
.ifdef NATIVE_TCP
        cmp #6
        beq net_tcp_sent
.endif
        topinc net_udp, 2
net_send:
        topinc net_tx, 2
.ifdef NATIVE_TCP
        lda ip_length
.else
        lda rxbuf+2
.endif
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
.ifdef NATIVE_TCP
        cpx ip_length
.else
        cpx rxbuf+2
.endif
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

.ifdef NATIVE_TCP
net_tcp_sent:
        inc tcp_tx
        jmp net_send

cmd_tcppoll:
        lda rxbuf+2
        cmp #1
        beq @time
        cmp #5
        bne @bad_request
        lda rxbuf+3
        cmp #1
        bne @bad_request
        lda rxbuf+4
        ora rxbuf+5
        beq @bad_request
        lda rxbuf+6
        ora rxbuf+7
        beq @bad_request
        jsr tcp_allocate
        bcs @bad_request
        jsr tcp_load
        ldx #3
@peer:  lda tcp_host,x
        sta tcp_peer,x
        dex
        bpl @peer
        ldx #1
@ports: lda rxbuf+4,x
        sta tcp_local,x
        lda rxbuf+6,x
        sta tcp_remote,x
        dex
        bpl @ports
        jsr tcp_buffer
        jsr tcp_connect
        jsr tcp_save
        jmp @result
@time:  jsr tcp_buffer
        lda rxbuf+3
        jsr tcp_elapsed
@result:
        sta txbuf+4
        cmp #0
        beq net_tcp_sent
        jmp net_short
@bad_request:
        jmp tcp_bad

tcp_buffer:
        lda #<(rxbuf+3)
        sta ip_ptr
        lda #>(rxbuf+3)
        sta ip_ptr+1
        rts

cmd_tcpstats:
        lda rxbuf+2
        bne tcp_bad
        ldx #tcp_stats_len-1
@copy:  ldy tcp_stat_offsets,x
        lda tcp_state,y
        sta txbuf+4,x
        dex
        bpl @copy
        lda packet_phase
        sta txbuf+4+tcp_stats_len
        .repeat 2, index
        lda packet_next+index
        sta txbuf+5+tcp_stats_len+index
        lda packet_total+index
        sta txbuf+7+tcp_stats_len+index
        .endrepeat
        lda tcp_slots
        sta txbuf+9+tcp_stats_len
        lda tcp_slots+TCP_FLOW
        sta txbuf+10+tcp_stats_len
        lda #tcp_stats_len+8
        sta tlen
        lda #ST_OK
        jmp reply
tcp_bad:
        lda #ST_BADLEN
        jmp reply

.segment "RODATA"
tcp_host: .byte 10,77,0,1
tcp_stat_offsets:
        .byte 0,tcp_local-tcp_state,tcp_local+1-tcp_state
        .byte tcp_remote-tcp_state,tcp_remote+1-tcp_state
        .byte tcp_window-tcp_state,tcp_window+1-tcp_state
        .byte tcp_pending_len-tcp_state,tcp_retx-tcp_state
        .byte tcp_resets-tcp_state,tcp_tx-tcp_state,tcp_rx-tcp_state
tcp_stats_len = *-tcp_stat_offsets
        .include "datagram.inc"
.endif
