; woz_hgr_pg.s -- Production clean-room 65C02 HGR PG decoder (A2-4319).
; ca65, 65C02, ZERO SMC, ZERO row LUT (25-entry RUN jump table + 24-step
; unrolled RUN tail).  Linked in the KEXT bank at $0200 (aux).
; Wire contract and ZP ABI: apps/maux/woz_hgr_pg.h.
; Frozen PG stream: header bit7=EOF, bit6/bits5 reserved for HGR (rejected),
; bits0-4 page; ops cmd-first: 0x00 end group, 0x01..0x18 RUN k (y_start +
; k bytes), 0x81..0x90 PAIRS n (n*(y,val)); anything else -> EINVAL.
; Budget: 16-bit MAX_OPS decremented once per op cmd (EOF header not counted).

        .setcpu "65C02"
        .org $0200

FIFO    = $C096
DSTP    = $F2
MAX_OPS = $F4
PAGE    = $F6
STATUS  = $F7
PAGEHI  = $F9

        .export woz_hgr_pg_decode, pg_start, pg_code_end
        .export pg_jt_start, pg_jt_end, pg_end

woz_hgr_pg_decode:
pg_start:
        stz STATUS
        lda PAGEHI
        cmp #$20
        beq @phi_ok
        cmp #$40
        bne pg_invalid
@phi_ok:
pg_group:
        lda FIFO
        sta PAGE
        bmi pg_ok               ; bit7 = EOF sentinel
        and #$60                ; reject bit6 Aux and bit5 reserved
        bne pg_invalid
        lda PAGE
        and #$1F
        ora PAGEHI
        sta DSTP+1
        stz DSTP
pg_op:
        lda MAX_OPS
        bne @o_take
        lda MAX_OPS+1
        beq pg_budget
        dec MAX_OPS+1
@o_take:
        dec MAX_OPS
        lda FIFO
        beq pg_group            ; 0x00 end group -> next header
        bmi pg_pairs
        cmp #25
        bcs pg_invalid
        asl a
        tax
        ldy FIFO                ; y_start (valid visible range producer)
        php
        sei
        sta $C004               ; RAMWRT = Main for HGR destination
        jmp (jt,x)              ; jt[1..24] -> step_23..step_0
pg_pairs:
        cmp #$91
        bcs pg_invalid
        and #$7F
        beq pg_invalid
        tax
        php
        sei
        sta $C004
pg_pair_loop:
        ldy FIFO
        lda FIFO
        sta (DSTP),y
        dex
        bne pg_pair_loop
        sta $C005
        plp
        bra pg_op
pg_ok:
        lda #0
pg_exit:
        sta STATUS
        rts
pg_invalid:
        lda #1
        bra pg_exit
pg_budget:
        lda #2
        bra pg_exit

pg_jt_start:
jt:
        .word pg_invalid        ; index 0 (cmd=0 handled above)
        .word pg_step_23        ; RUN 1
        .word pg_step_22        ; RUN 2
        .word pg_step_21
        .word pg_step_20
        .word pg_step_19
        .word pg_step_18
        .word pg_step_17
        .word pg_step_16
        .word pg_step_15
        .word pg_step_14
        .word pg_step_13
        .word pg_step_12
        .word pg_step_11
        .word pg_step_10
        .word pg_step_9
        .word pg_step_8
        .word pg_step_7
        .word pg_step_6
        .word pg_step_5
        .word pg_step_4
        .word pg_step_3
        .word pg_step_2
        .word pg_step_1
        .word pg_step_0         ; RUN 24
pg_jt_end:

pg_step_0:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_1:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_2:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_3:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_4:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_5:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_6:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_7:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_8:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_9:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_10:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_11:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_12:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_13:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_14:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_15:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_16:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_17:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_18:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_19:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_20:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_21:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_22:
        lda FIFO
        sta (DSTP),y
        iny
pg_step_23:
        lda FIFO
        sta (DSTP),y
        iny
pg_run_done:
        sta $C005
        plp
        jmp pg_op
pg_code_end:
pg_end:
