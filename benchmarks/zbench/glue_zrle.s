; sim65 glue: zrle (firmware/zcodec/rle.s)
        .export _dec_run, _dec_src, _dec_dst, _dec_end, _dec_out, _dec_status
        .importzp z_src, z_dst, z_end
        .import zdec_zrle, zdec_status
        .bss
_dec_src: .res 2
_dec_dst: .res 2
_dec_end: .res 2
_dec_out: .res 2
_dec_status: .res 1
        .code
_dec_run:
        ldx #1
:       lda _dec_src,x
        sta z_src,x
        lda _dec_dst,x
        sta z_dst,x
        lda _dec_end,x
        sta z_end,x
        dex
        bpl :-
        jsr zdec_zrle
        lda z_dst
        sta _dec_out
        lda z_dst+1
        sta _dec_out+1
        lda zdec_status
        sta _dec_status
        rts
