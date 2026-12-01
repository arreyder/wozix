; sim65 glue: bounded ZX02 (firmware/zcodec/zx02b.s). Limits: output
; pages up to and including the last page of dec_end-1; input pages up
; to $C0 (whole harness buffer); match source >= the first output page.
        .export _dec_run, _dec_src, _dec_dst, _dec_end, _dec_out, _dec_status
        .zeropage
zb_offhi: .res 1
zb_src:   .res 2
zb_dst:   .res 2
zb_bitr:  .res 1
zb_pntr:  .res 2
        .bss
_dec_src: .res 2
_dec_dst: .res 2
_dec_end: .res 2
_dec_out: .res 2
_dec_status: .res 1
zb_dlim:  .res 1
zb_slim:  .res 1
zb_base:  .res 2
zb_t:     .res 2
zb_atlim: .res 1
        .code
_dec_run:
        lda _dec_src
        sta zb_src
        lda _dec_src+1
        sta zb_src+1
        lda _dec_dst
        sta zb_dst
        lda _dec_dst+1
        sta zb_dst+1
        sta zb_base+1
        lda _dec_dst
        sta zb_base
        lda _dec_end            ; first page past the output: ceil(end / 256)
        cmp #1
        lda _dec_end+1
        adc #0
        sta zb_dlim
        lda #$C0
        sta zb_slim
        jsr zx02b_decode
        lda #0
        rol a                   ; C set: refused (status 1+A kept below)
        beq :+
        lda #1
:       sta _dec_status
        lda zb_dst
        sta _dec_out
        lda zb_dst+1
        sta _dec_out+1
        rts
        .segment "DECCODE"
        .include "zx02b.s"
