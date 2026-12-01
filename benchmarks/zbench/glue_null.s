; sim65 glue: no decoder (harness overhead baseline)
        .export _dec_run, _dec_src, _dec_dst, _dec_end, _dec_out, _dec_status
        .bss
_dec_src: .res 2
_dec_dst: .res 2
_dec_end: .res 2
_dec_out: .res 2
_dec_status: .res 1
        .code
_dec_run:
        lda _dec_dst
        sta _dec_out
        lda _dec_dst+1
        sta _dec_out+1
        lda #0
        sta _dec_status
        rts
