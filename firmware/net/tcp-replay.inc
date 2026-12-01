; The currently loaded TCP flow owns one replay buffer, immutable until ACK.
.segment "CODE"
.proc tcp_replay_store
        ldy tcp_slot
        bne @second
        sta tcp_replay_first,x
        rts
@second:
        sta tcp_replay_second,x
        rts
.endproc

.proc tcp_replay_byte
        lda tcp_slot
        bne @second
        lda tcp_replay_first,x
        rts
@second:
        lda tcp_replay_second,x
        rts
.endproc
