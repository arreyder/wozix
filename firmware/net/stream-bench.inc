; Foreground lab services. Reuse the HTTP app's per-flow bytes and its
; two-byte parser count. Source bytes are offset mod 256. Port 8000 sinks,
; 8001 emits 8192 bytes, 8002 echoes. One replay segment per flow.
BENCH_SOURCE = $41
BENCH_ECHO = $42
BENCH_BYTES = $2000

.segment "CODE"
.proc tcp_bench_open
        lda tcp_local
        beq @done
        lda tcp_local+1
        cmp #BENCH_SOURCE
        bne @done
        lda #>BENCH_BYTES
        sta tcp_http_seen+1
@done:  rts
.endproc

; Carry set means echo has no space for an additional accepted segment.
.proc tcp_bench_receive
        lda tcp_local
        beq @http
        lda tcp_local+1
        cmp #BENCH_ECHO
        bne @consume
        lda tcp_pending
        ora tcp_http_done
        bne @full
        ldx #0
        ldy tcp_data_at
        lda tcp_slot
        bne @copy_second
@copy:  lda (ip_ptr),y
        sta tcp_replay_first,x
        iny
        inx
        cpx tcp_rxlen
        bcc @copy
        bcs @stored
@copy_second:
        lda (ip_ptr),y
        sta tcp_replay_second,x
        iny
        inx
        cpx tcp_rxlen
        bcc @copy_second
@stored:
        stx tcp_http_done
@consume:
        clc
        rts
@http:
.ifndef NET_STANDALONE
        jsr tcp_http_input
.endif
        clc
        rts
@full:  sec
        rts
.endproc

; Carry clear forwards to HTTP. Otherwise A=0 emitted a packet, IP_QUIET
; suppresses FIN while data is queued, and 1 allows peer-FIN handling.
.proc tcp_bench_send
        lda tcp_local
        beq @http
        lda tcp_pending
        bne @wait
        lda tcp_local+1
        cmp #BENCH_SOURCE
        beq @source
        cmp #BENCH_ECHO
        bne @consumed
        ldx tcp_http_done
        beq @consumed
        lda tcp_window
        bne @echo
        cpx tcp_window+1
        bcc @echo
        bne @wait
@echo:  lda #0
        sta tcp_http_done
        lda #TCP_PSH|TCP_ACK
        bne @output
@http:  clc
        rts
@wait:  lda #IP_QUIET
        sec
        rts
@consumed:
        lda #1
        sec
        rts
@source:
        lda tcp_http_seen
        ora tcp_http_seen+1
        beq @consumed
        lda #TCP_MSS
        ldy tcp_window
        bne @remaining
        cmp tcp_window+1
        bcc @remaining
        lda tcp_window+1
        beq @wait
@remaining:
        ldy tcp_http_seen+1
        bne @count
        cmp tcp_http_seen
        bcc @count
        lda tcp_http_seen
@count: sta tcp_emit_len
        lda #0
        sec
        sbc tcp_http_seen
        ldx #0
@fill:  jsr tcp_replay_store
        clc
        adc #1
        inx
        cpx tcp_emit_len
        bcc @fill
        lda tcp_http_seen
        sec
        sbc tcp_emit_len
        sta tcp_http_seen
        bcs :+
        dec tcp_http_seen+1
:       lda tcp_http_seen
        ora tcp_http_seen+1
        beq @last
        ldx tcp_emit_len
        lda #TCP_PSH|TCP_ACK
        bne @output
@last:  ldx tcp_emit_len
        ldy #TCP_CLOSING
        sty tcp_state
        lda #TCP_FIN|TCP_PSH|TCP_ACK
@output:
        jsr tcp_queue
        sec
        rts
.endproc
