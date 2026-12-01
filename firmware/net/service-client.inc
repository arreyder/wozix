; Private netd application hooks. The maux service owns one active slot.
; The C wrapper stages at most 128 TX bytes and consumes one RX segment.
.import _send_bytes, _send_size, _recv_bytes, _recv_size, _send_fin
.export _socket_open, _socket_flush, _socket_state, _socket_pending

.segment "CODE"
tcp_bench_open:
        rts

.proc tcp_bench_receive
        lda _recv_size
        bne @full
        ldy tcp_data_at
        ldx #0
@copy:  lda (ip_ptr),y
        sta _recv_bytes,x
        iny
        inx
        cpx tcp_rxlen
        bcc @copy
        stx _recv_size
        clc
        rts
@full:  sec
        rts
.endproc

.proc tcp_bench_send
        lda tcp_pending
        bne @wait
        lda _send_size
        beq @fin
        lda tcp_window
        bne @copy_start
        lda tcp_window+1
        cmp _send_size
        bcc @wait
@copy_start:
        ldx #0
@copy:  lda _send_bytes,x
        sta tcp_replay_first,x
        inx
        cpx _send_size
        bcc @copy
        lda #0
        sta _send_size
        lda #TCP_PSH|TCP_ACK
        bne @emit
@fin:   lda _send_fin
        beq @idle
        lda #0
        sta _send_fin
        lda #TCP_CLOSING
        sta tcp_state
        ldx #0
        lda #TCP_FIN|TCP_ACK
@emit:  jsr tcp_queue
        sec
        rts
@wait:  lda #IP_QUIET
        sec
        rts
@idle:  lda #1
        sec
        rts
.endproc

_socket_state:
        lda tcp_slots
        rts

_socket_pending:
        lda tcp_slots+tcp_pending-tcp_state
        rts

; The test device exposes only one peer, 10.77.0.2:8002.
_socket_open:
        lda tcp_slots
        bne socket_quiet
        lda #0
        sta ip_length_hi
        sta tcp_slot
        jsr tcp_load
        ldx #3
@peer:  lda service_peer,x
        sta tcp_peer,x
        dex
        bpl @peer
        lda #$C0
        sta tcp_local
        lda #$31
        sta tcp_local+1
        lda #$1F
        sta tcp_remote
        lda #$42
        sta tcp_remote+1
        jsr tcp_connect
        jsr tcp_save
        jmp socket_length

_socket_flush:
        lda tcp_slots
        cmp #TCP_OPEN
        bne socket_quiet
        lda #0
        sta ip_length_hi
        sta tcp_slot
        jsr tcp_load
        jsr tcp_bench_send
        jsr tcp_save
        cmp #0
        bne socket_quiet
socket_length:
        lda ip_length
        ldx #0
        rts
socket_quiet:
        lda #0
        tax
        rts

.segment "RODATA"
service_peer: .byte 10,77,0,2
