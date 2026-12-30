; woz_dhgr_ps.s -- Production clean-room 65C02 flat-Main DHGR PS decoder
; (A2-4319).  ca65, 65C02, ZERO SMC, ZERO tables, flat Main $6000.
; Wire contract and ZP ABI: apps/maux/woz_dhgr_ps.h.
; 16-byte RUN slices, <=16-pair/output-byte PAIRS bracket,
; 16-bit MAX_OPS op budget, A=status (0 OK, 1 malformed/budget-exceeded).

        .setcpu "65C02"
        .org $6000

FIFO    = $C096
DSTP    = $F2
MAX_OPS = $F4
PAGE    = $F6
COUNT   = $F8

        .export woz_dhgr_ps_decode, ps_start, ps_code_end, ps_end

woz_dhgr_ps_decode:
ps_start:
ps_group:
        lda FIFO
        sta PAGE
        bmi ps_done             ; bit7 EOF
        bit #$20                ; reject reserved bit5
        bne ps_error
        and #$1F
        ora #$20
        sta DSTP+1
        stz DSTP
ps_op:
        lda MAX_OPS
        bne @o_take
        lda MAX_OPS+1
        beq ps_error            ; budget exhausted
        dec MAX_OPS+1
@o_take:
        dec MAX_OPS
        lda FIFO
        beq ps_group            ; 0x00 end group
        bmi ps_pairs
        cmp #25
        bcs ps_error
        sta COUNT
        ldy FIFO                ; y_start
ps_run_slice:
        ldx COUNT
        cpx #17
        bcc @run_go
        ldx #16
@run_go:
        php
        jsr ps_setup
ps_run_copy:
        lda FIFO
        sta (DSTP),y
        iny
        dec COUNT
        dex
        bne ps_run_copy
        bra ps_slice_done
ps_pairs:
        cmp #$91
        bcs ps_error
        and #$7F
        beq ps_error
        tax
        php
        jsr ps_setup
ps_pair_loop:
        ldy FIFO
        lda FIFO
        sta (DSTP),y
        dex
        bne ps_pair_loop
        stz COUNT
ps_slice_done:
        stz $C054               ; canonical page1
        stz $C000               ; CLR80STORE before unlocking
        plp
        lda COUNT
        bne ps_run_slice
        bra ps_op
ps_setup:
        sei
        stz $C073               ; Aux Bank 0
        stz $C001               ; SET80STORE
        bit PAGE                ; V = bit6 bank (N = bit7 EOF=0)
        stz $C054               ; default Main / page1
        bvc @done               ; V=0 -> Main
        stz $C055               ; Aux-0 aperture
@done:
        rts
ps_done:
        lda #0
        bra ps_cleanup
ps_error:
        lda #1
ps_cleanup:
        rts
ps_code_end:
ps_end:
