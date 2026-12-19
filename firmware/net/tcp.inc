; Bounded TCP endpoint for the isolated native IPv4 experiment.
; Two peers, one retransmittable segment per peer, no link dependencies.
TCP_SYN_RCVD = 1
TCP_OPEN = 2
TCP_CLOSING = 3
TCP_FIN_WAIT = 4
TCP_SYN_SENT = 5
TCP_TIME_WAIT = 6
TCP_ACK = $10
TCP_SYN = $02
TCP_FIN = $01
TCP_RST = $04
TCP_PSH = $08
IP_QUIET = 9
IP_BUSY = 10
TCP_MSS = 200
.ifndef TCP_RX_WINDOW
TCP_RX_WINDOW = TCP_MSS
.endif
.assert TCP_RX_WINDOW >= TCP_MSS && TCP_RX_WINDOW <= 255, error, "unsupported receive window"

.macro tcp_read offset, dest, count
        .repeat count, i
        ldy #offset+i
        lda (ip_ptr),y
        sta dest+i
        .endrepeat
.endmacro

.macro tcp_write src, offset, count
        ldy #offset
        .repeat count, i
        lda src+i
        sta (ip_ptr),y
        iny
        .endrepeat
.endmacro

; Return Z exactly when the on-wire field equals the stored bytes.
.macro tcp_match offset, src, count
        ldy #offset
        ldx #0
:       lda (ip_ptr),y
        cmp src,x
        bne :+
        iny
        inx
        cpx #count
        bcc :-
:       ; unequal unsigned comparisons also leave Z clear
.endmacro

.segment "CODE"
.proc tcp_init
        ldx #tcp_end-tcp_state-1
        lda #0
@zero:  sta tcp_state,x
        dex
        bpl @zero
        inc tcp_epoch
        rts
.endproc

.proc ip_tcp
        inc tcp_rx
        lda ip_length_hi
        bne @length
        lda ip_length
        cmp #IP_MTU+1
        bcs @length
        cmp #40
        bcs :+
        lda #IP_LENGTH
        rts
:       ldy #32
        lda (ip_ptr),y
        and #$F0
        lsr a
        lsr a
        cmp #20
        bcc @length
        clc
        adc #20
        cmp ip_length
        beq :+
        bcs @length
:       sta tcp_data_at
        sec
        lda ip_length
        sbc tcp_data_at
        sta tcp_rxlen
        jsr tcp_checksum
        beq :+
        lda #IP_BODY_SUM
        rts
:       ldy #33
        lda (ip_ptr),y
        sta tcp_flags
        jsr tcp_lookup
        bcc @selected
        jsr tcp_allocate
        bcs @full
@selected:
        jsr tcp_load
        jsr tcp_input
        jmp tcp_save
@full:  lda #IP_BUSY
        rts
@length:
        lda #IP_LENGTH
        rts
.endproc

; Select a peer without touching the live working record.
.proc tcp_lookup
        ldx #0
@candidate:
        lda tcp_slots,x
        beq @next
        .repeat 4, i
        ldy #12+i
        lda (ip_ptr),y
        cmp tcp_slots+tcp_peer-tcp_state+i,x
        bne @next
        .endrepeat
        .repeat 2, i
        ldy #20+i
        lda (ip_ptr),y
        cmp tcp_slots+tcp_remote-tcp_state+i,x
        bne @next
        ldy #22+i
        lda (ip_ptr),y
        cmp tcp_slots+tcp_local-tcp_state+i,x
        bne @next
        .endrepeat
        stx tcp_slot
        clc
        rts
@next:  cpx #0
        bne @none
        ldx #TCP_FLOW
        bne @candidate
@none:  sec
        rts
.endproc

.proc tcp_allocate
        ldx #0
        lda tcp_slots
        beq @available
        ldx #TCP_FLOW
        lda tcp_slots,x
        bne @full
@available:
        stx tcp_slot
        clc
        rts
@full:  sec
        rts
.endproc

.proc tcp_load
        ldx tcp_slot
        ldy #0
@copy:  lda tcp_slots,x
        sta tcp_state,y
        inx
        iny
        cpy #TCP_FLOW
        bcc @copy
        rts
.endproc

.proc tcp_save
        pha
        ldx tcp_slot
        ldy #0
@copy:  lda tcp_state,y
        sta tcp_slots,x
        inx
        iny
        cpy #TCP_FLOW
        bcc @copy
        pla
        rts
.endproc

.proc tcp_input
        lda tcp_state
        bne @connected
        lda tcp_flags
        and #(TCP_SYN|TCP_ACK|TCP_RST|TCP_FIN)
        cmp #TCP_SYN
        bne @listen_ignore
        ldy #22
        lda (ip_ptr),y
.if .defined(TCP_STREAM) .and (.not .defined(NET_SERVICE))
        cmp #$1F
        bne :+
        iny
        lda (ip_ptr),y
        sec
        sbc #$40
        cmp #3
        bcs @listen_ignore
        jmp tcp_listen
:       cmp #0
.endif
.ifdef NET_STANDALONE
        jmp @listen_ignore
.else
        bne @listen_ignore
        iny
        lda (ip_ptr),y
        cmp #80
        bne @listen_ignore
        jmp tcp_listen
.endif
@listen_ignore:
        lda #IP_QUIET
        rts
@connected:
        lda tcp_state
        cmp #TCP_SYN_SENT
        bne :+
        jmp tcp_active_reply
:       lda tcp_flags
        and #TCP_RST
        bne @reset
        tcp_match 24, tcp_rcv, 4
        bne @badseq
        lda tcp_flags
        and #TCP_SYN|TCP_ACK
        cmp #TCP_ACK
        bne @quiet
        jmp tcp_sequenced
@reset:
        tcp_match 24, tcp_rcv, 4
        bne @quiet
        jsr tcp_release
        inc tcp_resets
@quiet: lda #IP_QUIET
        rts
@badseq:
        lda tcp_state
        cmp #TCP_SYN_RCVD
        bne :+
        lda tcp_flags
        and #TCP_SYN|TCP_ACK
        cmp #TCP_SYN
        bne @quiet
        jmp tcp_replay
:       jmp tcp_send_ack
.endproc

.proc tcp_listen
        jsr tcp_new
        tcp_read 12, tcp_peer, 4
        tcp_read 20, tcp_remote, 2
        tcp_read 22, tcp_local, 2
.ifdef TCP_STREAM
        jsr tcp_bench_open
.endif
        tcp_read 24, tcp_rcv, 4
        lda #1
        jsr tcp_advance_rx
        lda #TCP_SYN_RCVD
        sta tcp_state
        lda #TCP_SYN|TCP_ACK
        ldx #0
        jmp tcp_queue
.endproc

; Active probe uses the adapter's peer and port arguments.
.proc tcp_connect
        jsr tcp_new
        lda #TCP_SYN_SENT
        sta tcp_state
        lda #TCP_SYN
        ldx #0
        jmp tcp_queue
.endproc

.proc tcp_active_reply
        lda tcp_flags
        and #TCP_SYN|TCP_ACK|TCP_RST|TCP_FIN
        cmp #TCP_SYN|TCP_ACK
        beq @synack
        cmp #TCP_RST|TCP_ACK
        bne @quiet
        tcp_match 28, tcp_snd_end, 4
        bne @quiet
        jsr tcp_release
        inc tcp_resets
@quiet: lda #IP_QUIET
        rts
@synack:
        tcp_match 28, tcp_snd_end, 4
        beq :+
        jmp @quiet
:
        tcp_read 24, tcp_rcv, 4
.ifdef NET_SERVICE
        ; The initial peer credit is needed before the client can write.
        tcp_read 34, tcp_window, 2
.endif
        lda #1
        jsr tcp_advance_rx
        jsr tcp_acknowledge
        lda #TCP_OPEN
        sta tcp_state
        jmp tcp_send_ack
.endproc

.proc tcp_sequenced
        tcp_match 28, tcp_snd_end, 4
        bne @prior_ack
        ldx tcp_pending
        beq @accepted
        jsr tcp_acknowledge
        lda tcp_state
        cmp #TCP_SYN_RCVD
        bne :+
        lda #TCP_OPEN
        sta tcp_state
        bne @accepted
:       cmp #TCP_CLOSING
        bne @accepted
        lda #TCP_FIN_WAIT
        sta tcp_state
        bne @accepted
@prior_ack:
        tcp_match 28, tcp_snd, 4
        beq :+
        jmp @ack
:
        lda tcp_state
        cmp #TCP_SYN_RCVD
        bne @accepted
        jmp @quiet
@accepted:
        lda tcp_state
        cmp #TCP_TIME_WAIT
        bne :+
        jmp @quiet
:       lda #120
        sta tcp_idle
        tcp_read 34, tcp_window, 2
        lda tcp_rxlen
        beq @fin
.ifdef TCP_STREAM
        jsr tcp_bench_receive
        bcc @advance
        jmp tcp_send_ack
@advance:
.else
        jsr tcp_http_input
.endif
        lda tcp_rxlen
        jsr tcp_advance_rx
@fin:   lda tcp_flags
        and #TCP_FIN
        beq @next
        jsr tcp_advance_rx
        lda #1
        sta tcp_peer_fin
@next:  lda tcp_state
        cmp #TCP_FIN_WAIT
        bne @app
        lda tcp_peer_fin
        beq @quiet
        lda #TCP_TIME_WAIT
        sta tcp_state
        lda #20
        sta tcp_idle
        jmp tcp_send_ack
@app:   cmp #TCP_OPEN
        bne @maybe_ack
.ifdef TCP_STREAM
        jsr tcp_bench_send
        bcc @http
        cmp #0
        beq @return
        cmp #IP_QUIET
        beq @maybe_ack
        jmp @maybe_fin
@return:
        rts
@http:
.endif
.ifndef NET_STANDALONE
        lda tcp_http_done
        beq @maybe_fin
        lda tcp_window
        bne @respond
        lda tcp_window+1
        cmp #http_size+1
        bcc @maybe_ack
@respond:
        jsr http_snapshot
        lda #TCP_CLOSING
        sta tcp_state
        lda #TCP_FIN|TCP_PSH|TCP_ACK
        ldx #http_size
        jmp tcp_queue
.endif
@maybe_fin:
.ifdef TCP_STREAM
        lda tcp_pending
        bne @maybe_ack
.endif
        lda tcp_peer_fin
        beq @maybe_ack
        lda #TCP_CLOSING
        sta tcp_state
        lda #TCP_FIN|TCP_ACK
        ldx #0
        jmp tcp_queue
@maybe_ack:
        lda tcp_rxlen
        ora tcp_peer_fin
        beq @quiet
@ack:   jmp tcp_send_ack
@quiet: lda #IP_QUIET
        rts
.endproc

.proc tcp_new
        lda #0
        sta tcp_http_pos
        sta tcp_http_seen
        sta tcp_http_seen+1
        sta tcp_http_done
        sta tcp_peer_fin
        sta tcp_pending
        sta tcp_pending_len
        sta tcp_window
        sta tcp_window+1
        sta tcp_rcv
        sta tcp_rcv+1
        sta tcp_rcv+2
        sta tcp_rcv+3
        lda #$42
        sta tcp_snd
        inc tcp_epoch
        lda tcp_epoch
        sta tcp_snd+1
        lda tcp_clock+1
        sta tcp_snd+2
        lda tcp_clock
        sta tcp_snd+3
        lda #120
        sta tcp_idle
        rts
.endproc

.proc tcp_acknowledge
        ldx #3
@copy:  lda tcp_snd_end,x
        sta tcp_snd,x
        dex
        bpl @copy
        lda #0
        sta tcp_pending
        sta tcp_pending_len
        rts
.endproc

.proc tcp_advance_rx
        ldx #3
        clc
        adc tcp_rcv,x
        sta tcp_rcv,x
@carry: bcc @done
        dex
        bmi @done
        inc tcp_rcv,x
        beq @carry
@done:  rts
.endproc

; Find a complete header terminator across received segments. Bound the
; experimental request to 1024 bytes. Only a GET prefix selects the app.
.ifndef NET_STANDALONE
.proc tcp_http_input
        ldy tcp_data_at
@byte:  lda tcp_http_seen+1
        cmp #4
        bcs @done
        ldx tcp_http_seen
        cpx #4
        bcs @delimiter
        lda tcp_http_seen+1
        bne @delimiter
        lda (ip_ptr),y
        cmp http_get,x
        bne @invalid
@delimiter:
        ldx tcp_http_pos
        lda (ip_ptr),y
        cmp http_crlf,x
        beq @same
        ldx #0
        cmp #13
        bne @save
@same:  inx
        cpx #4
        beq @complete
@save:  stx tcp_http_pos
        inc tcp_http_seen
        bne :+
        inc tcp_http_seen+1
:       iny
        cpy ip_length
        bcc @byte
@done:  rts
@complete:
        lda #1
        sta tcp_http_done
        rts
@invalid:
        lda #4
        sta tcp_http_seen+1
        rts
.endproc
.endif

.proc tcp_send_ack
        lda #TCP_ACK
        ldx #0
        jmp tcp_emit
.endproc

; Queue a SYN, FIN, or data against SND.UNA and retain its exact payload.
.proc tcp_queue
        sta tcp_pending
        stx tcp_pending_len
        lda tcp_clock
        sta tcp_previous
        lda tcp_clock+1
        sta tcp_previous+1
        ldy #3
@copy:  lda tcp_snd,y
        sta tcp_snd_end,y
        dey
        bpl @copy
        txa
        ldy tcp_pending
        pha
        tya
        and #(TCP_SYN|TCP_FIN)
        beq @add
        pla
        clc
        adc #1
        pha
@add:   pla
        ldy #3
        clc
        adc tcp_snd_end,y
        sta tcp_snd_end,y
@carry: bcc @armed
        dey
        bmi @armed
        lda tcp_snd_end,y
        adc #0
        sta tcp_snd_end,y
        bcs @carry
@armed: lda #10
        sta tcp_timeout
        sta tcp_rto
        lda #0
        sta tcp_tries
        jmp tcp_replay
.endproc

.proc tcp_replay
        lda tcp_pending
        ldx tcp_pending_len
        jmp tcp_emit
.endproc

; Called by the link adapter with elapsed deciseconds. The target owns
; timeout and retransmission decisions. A host poll only supplies time.
.proc tcp_elapsed
        clc
        adc tcp_clock
        sta tcp_clock
        bcc :+
        inc tcp_clock+1
:       lda tcp_turn
        eor #TCP_FLOW
        sta tcp_turn
        sta tcp_slot
        jsr tcp_service_slot
        cmp #IP_QUIET
        bne @done
        lda tcp_slot
        eor #TCP_FLOW
        sta tcp_slot
        jmp tcp_service_slot
@done:  rts
.endproc

.proc tcp_service_slot
        ldx tcp_slot
        lda tcp_slots,x
        beq @quiet
        jsr tcp_load
        lda tcp_clock
        sec
        sbc tcp_previous
        tax
        lda tcp_clock+1
        sbc tcp_previous+1
        beq :+
        ldx #255
:       cpx #0
        beq @quiet
        stx tcp_elapsed_count
        lda tcp_clock
        sta tcp_previous
        lda tcp_clock+1
        sta tcp_previous+1
        jsr tcp_timer
        jmp tcp_save
@quiet: lda #IP_QUIET
        rts
.endproc

.proc tcp_timer
        lda tcp_pending
        bne @pending
        lda tcp_idle
        sec
        sbc tcp_elapsed_count
        bcc @expire
        beq @expire
        sta tcp_idle
@quiet: lda #IP_QUIET
        rts
@pending:
        lda tcp_timeout
        sec
        sbc tcp_elapsed_count
        bcc @retry
        beq @retry
        sta tcp_timeout
        bne @quiet
@retry: inc tcp_tries
        lda tcp_tries
        cmp #5
        bcs @expire
        inc tcp_retx
        asl tcp_rto
        lda tcp_rto
        cmp #80
        bcc :+
        lda #80
        sta tcp_rto
:       sta tcp_timeout
        jmp tcp_replay
@expire:
        jsr tcp_release
        beq @quiet
.endproc

.proc tcp_release
        lda #0
        sta tcp_state
        sta tcp_pending
        sta tcp_pending_len
        rts
.endproc

.proc tcp_emit
        sta tcp_emit_flags
        stx tcp_emit_len
        lda #40
        sta tcp_header
        lda tcp_emit_flags
        and #TCP_SYN
        beq :+
        lda #44
        sta tcp_header
:       txa
        clc
        adc tcp_header
        sta ip_length
        ldy #0
        lda #0
@zero:  sta (ip_ptr),y
        iny
        cpy tcp_header
        bcc @zero
        ldy #0
        lda #$45
        sta (ip_ptr),y
        ldy #3
        lda ip_length
        sta (ip_ptr),y
        ldy #8
        lda #64
        sta (ip_ptr),y
        iny
        lda #6
        sta (ip_ptr),y
        tcp_write ip_address, 12, 4
        tcp_write tcp_peer, 16, 4
        tcp_write tcp_local, 20, 2
        tcp_write tcp_remote, 22, 2
        lda tcp_pending
        beq @base_seq
        lda tcp_emit_flags
        cmp #TCP_ACK
        bne @base_seq
        tcp_write tcp_snd_end, 24, 4
        jmp @ack
@base_seq:
        tcp_write tcp_snd, 24, 4
@ack:   tcp_write tcp_rcv, 28, 4
        lda #$50
        ldx tcp_header
        cpx #40
        beq :+
        lda #$60
:       ldy #32
        sta (ip_ptr),y
        iny
        lda tcp_emit_flags
        sta (ip_ptr),y
        iny
        iny
        lda #TCP_RX_WINDOW
        sta (ip_ptr),y
        lda tcp_header
        cmp #44
        bne @body
        ldy #40
        lda #2
        sta (ip_ptr),y
        iny
        lda #4
        sta (ip_ptr),y
        ldy #43
        lda #TCP_MSS
        sta (ip_ptr),y
@body:  ldx #0
        ldy tcp_header
@copy:  cpx tcp_emit_len
        bcs @sums
        jsr tcp_replay_byte
        sta (ip_ptr),y
        inx
        iny
        bne @copy
@sums:  jsr tcp_checksum
        ldy #36
        jsr ip_store_sum
        lda #20
        ldy #0
        jsr ip_checksum
        ldy #10
        jsr ip_store_sum
        lda #0
        rts
.endproc

.proc tcp_checksum
        lda #20
        ldy #12
        jsr ip_checksum
        lda ip_length
        sec
        sbc #14                 ; TCP length plus IP protocol
        clc
        adc ip_sumlo
        bcc :+
        inc ip_sumhi
        bne :+
        adc #0
:       sta ip_sumlo
        ldy #20
        lda ip_length
        jmp ip_add_words
.endproc

.segment "RODATA"
.ifndef NET_STANDALONE
http_get: .byte "GET "
http_crlf: .byte 13,10,13,10
.endif

.segment "DATA"
tcp_epoch:         .byte 0
tcp_state:
tcp_phase = tcp_state
                   .byte 0
tcp_peer:          .res 4
tcp_local:         .res 2
tcp_remote:        .res 2
tcp_rcv:           .res 4
tcp_snd:           .res 4
tcp_snd_end:       .res 4
tcp_peer_fin:      .res 1
tcp_pending:       .res 1
tcp_pending_len:   .res 1
tcp_window:        .res 2
tcp_http_seen:     .res 2
tcp_http_pos:      .res 1
tcp_http_done:     .res 1
tcp_timeout:       .res 1
tcp_rto:           .res 1
tcp_tries:         .res 1
tcp_idle:          .res 1
tcp_previous:      .res 2
TCP_FLOW = *-tcp_state
tcp_slots:         .res TCP_FLOW*2
tcp_slot:          .res 1
tcp_turn:          .res 1
tcp_flags:         .res 1
tcp_data_at:       .res 1
tcp_rxlen:         .res 1
tcp_clock:         .res 2
tcp_elapsed_count: .res 1
tcp_emit_flags:    .res 1
tcp_emit_len:      .res 1
tcp_header:        .res 1
tcp_retx:          .res 1
tcp_resets:        .res 1
tcp_tx:            .res 1
tcp_rx:            .res 1
tcp_end:
