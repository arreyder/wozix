; sim65 exercises the same NMOS packet core linked outside A2MON.
.setcpu "6502"
.import net_reset, net_input, net_tick
.importzp net_packet_ptr
.export _main

.segment "CODE"
_main:
        cld
        jsr net_reset
        lda #<workspace
        sta net_packet_ptr
        lda #>workspace
        sta net_packet_ptr+1
        lda #65
        ldx #2
        jsr net_input
        cmp #1
        bne @fail
        txa
        bne @fail
        tya
        bne @fail
        ldx #echo_len-1
:       lda echo,x
        sta workspace,x
        dex
        bpl :-
        lda #echo_len
        ldx #0
        jsr net_input
        cmp #0
        bne @fail
        cpx #echo_len
        bne @fail
        cpy #0
        bne @fail
        lda workspace+20
        bne @fail
        lda workspace+28
        cmp #$5A
        bne @fail
        ldx #syn_len-1
:       lda syn,x
        sta workspace,x
        dex
        bpl :-
        lda #syn_len
        ldx #0
        jsr net_input
        cmp #0
        bne @fail
        cpx #44
        bne @fail
        lda workspace+33
        cmp #$12
        bne @fail
        ldx #43
:       lda workspace,x
        sta first,x
        dex
        bpl :-
        lda #10
        jsr net_tick
        cmp #0
        bne @fail
        cpx #44
        bne @fail
        ldx #43
:       lda workspace,x
        cmp first,x
        bne @fail
        dex
        bpl :-
        lda #0
        tax
        rts
@fail:  lda #1
        ldx #0
        rts

.segment "RODATA"
echo:   .byte $45,$00,$00,$1D,$00,$00,$40,$00,$40,$01,$26,$44,$0A,$4D,$00,$01,$0A,$4D,$00,$02
        .byte $08,$00,$9D,$FD,$00,$01,$00,$01,$5A
echo_len = *-echo
syn:    .byte $45,$00,$00,$28,$00,$00,$40,$00,$40,$06,$26,$34,$0A,$4D,$00,$01,$0A,$4D,$00,$02
        .byte $98,$8A,$1F,$40,$00,$00,$00,$01,$00,$00,$00,$00,$50,$02,$00,$C8,$E2,$B2,$00,$00
syn_len = *-syn

.segment "BSS"
workspace: .res 576
first:  .res 44
