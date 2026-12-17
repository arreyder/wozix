; A2CoGS micro-driver: the card's frame protocol over its two FIFOs, linked in the shared LC
; RAM above w5100.drv. See cogs-abi.md; the contract is the card's Technical Reference.
;
; A2-1384: mailbox + 0 (the slot this driver found, 0 when absent) is read by the kernel's
; SYS_KSTAT op 3 hardware capability map (src/kernel/ksthw.s): it scans this arena for the
; A2DV header and this name, sets the CoGS capability bit, and takes the slot from mailbox+0
; through the discoverable header+24 word below. Keep that byte the slot. The async FIFO
; service is userland (sdk/maux/include/cogs.h); this driver is unchanged by it.
; link: $F000
        .setcpu "65C02"
        .include "drv.inc"
        .include "sock.inc"

; Why a call fails (mailbox reason byte; 0 after a success)
R_ABSENT  = 1                   ; no CoGS was found at boot
R_BADOP   = 2                   ; no such operation
R_BADBUF  = 3                   ; a buffer is not main memory below $C000, or a length is too long
R_TXFULL  = 4                   ; the card never had room for a byte
R_TIMEOUT = 5                   ; the reply, or a byte of a frame, did not come in time
R_TRUNC   = 6                   ; the reply was longer than the buffer; the rest was consumed
R_CARD    = 7                   ; the card refused the command (ERROR with socket $FF)
R_SYNC    = 8                   ; the parser did not re-arm after a resynchronize

BI_SLOTTYPE   = $031A           ; a2boot's slot classification, one byte a slot
BIS_SMARTPORT = 1
EV_ERROR      = $93
MAXPAYLOAD    = $0800           ; host to card

        .segment "CODE"
        drv_header "cogs", DRVT_GENERIC, DRVF_RESIDENT, init, entry
        .word mailbox           ; discoverable at header + 24

; Every I/O instruction is absolute, never indexed: a read of DATA pops the card's FIFO, so
; no dummy cycle may touch it. patch_io rewrites each operand's low byte for the slot.
;
; The card's FIFOs cannot be trusted to be at a frame boundary: after __init the kernel's
; TIMER_PROBE looks for a mouse in slot 5 by writing $FF to $C0D0 and reading it back, which
; a CoGS there takes as a byte of a command (and may answer with one of a reply). So the
; first operation after init, and the first after a timeout, resynchronizes (`dirty`).
get_data:   lda $C080
            rts
put_data:   sta $C080
            rts
get_status: lda $C081
            rts
get_rxlo:   lda $C082           ; latches RXHI
            rts
get_rxhi:   lda $C083
            rts
put_ctrl:   sta $C084
            rts
get_id:     lda $C085
            rts
get_ver:    lda $C086
            rts
get_sync:   lda $C08A
            rts

; A = slot 1..7. Only code bytes in this driver image are modified.
patch_io:
        asl a
        asl a
        asl a
        asl a
        ora #$80
        sta get_data+1          ; +0 DATA, and every streaming access to it
        sta put_data+1
        .repeat 8, I
        sta .ident(.sprintf("tx_s%d", I))+1
        sta .ident(.sprintf("rx_l%d", I))+1
        .endrepeat
        sta tx_sr+1
        sta rx_lr+1
        inc a
        sta get_status+1        ; +1
        inc a
        sta get_rxlo+1          ; +2
        inc a
        sta get_rxhi+1          ; +3
        inc a
        sta put_ctrl+1          ; +4
        inc a
        sta get_id+1            ; +5
        inc a
        sta get_ver+1           ; +6
        clc
        adc #4
        sta get_sync+1          ; +A
        rts

; Is there a CoGS in slot A? Three registers, read eight times each, and nothing written: the
; ID is $A2, the VERSION a steady byte that is not $00, $FF or the ID (a bus stuck or floating
; at one value answers both the same), STATUS not $FF. DATA is never read here.
probe:  jsr patch_io
        ldx #8
pr_next:
        jsr get_id
        cmp #$A2
        bne pr_miss
        jsr get_ver
        cpx #8
        bne pr_same
        sta version
        cmp #0
        beq pr_miss
        cmp #$FF
        beq pr_miss
        cmp #$A2
        beq pr_miss
pr_same:
        cmp version
        bne pr_miss
        jsr get_status
        cmp #$FF
        beq pr_miss
        dex
        bne pr_next
        clc
        rts
pr_miss:
        sec
        rts

init:   stz mailbox             ; slot 0 means absent
        lda #3                  ; slot 3 first: its ROM is hidden by the 80-column
        sta scan                ; firmware, its registers are not
        jsr probe
        bcc in_found
        lda #1
        sta scan
in_next:
        ldx scan
        cpx #3
        beq in_skip
        lda BI_SLOTTYPE,x       ; a CoGS has a SmartPort ROM: no other slot is read
        cmp #BIS_SMARTPORT
        bne in_skip
        txa
        jsr probe
        bcc in_found
in_skip:
        inc scan
        lda scan
        cmp #8
        bne in_next
        lda #<msg_none
        ldx #>msg_none
        clc                     ; absence is not a loader error
        rts
in_found:
        jsr claim
        lda scan
        sta mailbox
        ora #'0'
        sta msg_slot
        sta msg_mute_slot
        lda version
        sta mb_version
        stz reason
        jsr op_ping             ; the card is identified: ask it for its firmware
        bcs in_mute
        ldx #0
        lda mb_fwmaj
        jsr put_dec
        lda #'.'
        sta msg_fw,x
        inx
        lda mb_fwmin
        jsr put_dec
        stz msg_fw,x
        lda #1
        sta dirty               ; the kernel has not finished poking slots yet
        lda #<msg_ok
        ldx #>msg_ok
        clc
        rts
in_mute:
        lda #1
        sta dirty
        lda #<msg_mute
        ldx #>msg_mute
        clc
        rts

; The shared socket hook (drv/sock-abi.md): the first socket driver that finds its hardware
; keeps it. w5100.drv loads first, so a machine with both uses the W5100.
claim:  lda SK_HOOK+1
        bne :+
        lda #<sk_entry
        sta SK_HOOK
        lda #>sk_entry
        sta SK_HOOK+1
:       rts

; No socket operations yet: the card has client sockets only (no listen or accept), and what
; arrives is pushed on one FIFO for all four. Every call says so.
sk_entry:
        lda #SKE_NOSYS
        sec
        rts

; A in decimal at msg_fw,X, no leading zeros. Advances X.
put_dec:
        ldy #'0'-1
pd_h:   iny
        sec
        sbc #100
        bcs pd_h
        adc #100
        stz hundreds
        cpy #'0'
        beq pd_tens
        inc hundreds
        pha
        tya
        sta msg_fw,x
        inx
        pla
pd_tens:
        ldy #'0'-1
pd_t:   iny
        sec
        sbc #10
        bcs pd_t
        adc #10
        cpy #'0'
        bne pd_st
        ldy hundreds
        beq pd_one
        ldy #'0'
pd_st:  pha
        tya
        sta msg_fw,x
        inx
        pla
pd_one: ora #'0'
        sta msg_fw,x
        inx
        rts

; A = operation. The caller keeps LC main RAM mapped and holds exclusive ownership of the
; card. No zero page is borrowed; IRQs keep their incoming state.
; Result A=0/C clear on success, A=1/C set on a failure, and the mailbox's reason says why.
entry:  sta operation
        php
        cld
        stz reason
        lda mailbox
        bne en_present
        lda #R_ABSENT
        bra en_fail
en_present:
        lda operation
        cmp #5
        bcs en_badop
        cmp #3                  ; 0 to 2 use the FIFOs: from a frame boundary
        bcs en_run
        lda dirty
        beq en_run
        jsr op_resync
        bcs en_done
        stz dirty
en_run: lda operation
        asl a
        tax
        jsr en_call
        php                     ; after a timeout the two sides may disagree
        lda reason
        cmp #R_TIMEOUT
        bne en_kept
        lda #1
        sta dirty
en_kept:
        plp
        bra en_done
en_badop:
        lda #R_BADOP
en_fail:
        sta reason
        sec
en_done:
        lda #0
        adc #0                  ; carry from the operation becomes 0/1
        sta err
        plp                     ; restore the caller's I and decimal flags
        lda err
        beq en_ok
        sec
        rts
en_ok:  clc
        rts
en_call:
        jmp (optab,x)
optab:  .word op_ping, op_command, op_poll, op_resync, op_status

op_status:
        jsr get_status
        sta mb_status
        clc
        rts

; PING: the firmware version and capability byte, into the mailbox.
op_ping:
        stz txlen
        stz txlen+1
        lda #$80
        sta expect
        lda #<mb_fwmaj          ; four bytes of the reply, into the image
        sta rxptr
        lda #>mb_fwmaj
        sta rxptr+1
        lda #4
        sta rxcap
        stz rxcap+1
        lda #0
        jmp transact

op_command:
        lda mb_txlen+1          ; at most 2048 bytes to the card
        cmp #>MAXPAYLOAD
        bcc oc_len
        bne oc_bad
        lda mb_txlen
        bne oc_bad
oc_len: lda mb_txlen
        sta txlen
        ora mb_txlen+1
        sta tmp                 ; 0: no payload, so no buffer to check
        lda mb_txlen+1
        sta txlen+1
        lda tmp
        beq oc_rx
        lda mb_txbuf
        sta txptr
        ldx mb_txbuf+1
        stx txptr+1
        jsr bufcheck_tx
        bcs oc_bad
oc_rx:  jsr rx_args
        bcs oc_bad
        lda mb_expect
        bne oc_expect
        lda mb_op
        ora #$80
oc_expect:
        sta expect
        lda mb_op
        jmp transact
oc_bad: lda #R_BADBUF
        sta reason
        sec
        rts

; The caller's receive buffer, checked.
rx_args:
        lda mb_rxcap
        sta rxcap
        sta blen
        lda mb_rxcap+1
        sta rxcap+1
        sta blen+1
        lda mb_rxbuf
        sta rxptr
        ldx mb_rxbuf+1
        stx rxptr+1
        lda rxcap
        ora rxcap+1
        beq ra_ok               ; nothing will be stored
        lda rxptr
        ldx rxptr+1
        jmp bufcheck
ra_ok:  clc
        rts

bufcheck_tx:
        lda txlen
        sta blen
        lda txlen+1
        sta blen+1
        lda txptr
        ldx txptr+1
; A = buffer low, X = buffer high, blen = length. Main memory only: $0200 up to $C000.
bufcheck:
        cpx #2
        bcc bc_bad
        cpx #$C0
        bcs bc_bad
        stx tmp
        clc
        adc blen                ; the end, one past the last byte, may be $C000 itself
        tax
        lda tmp
        adc blen+1
        bcs bc_bad
        cmp #$C0
        bcc bc_ok
        bne bc_bad
        cpx #0
        bne bc_bad
bc_ok:  clc
        rts
bc_bad: sec
        rts

; Send the command A with txlen bytes at txptr, then read frames until the one with opcode
; `expect`, skipping events by their length; its payload goes to rxptr, at most rxcap bytes.
transact:
        sta curop
        stz mb_events
        stz mb_rop
        stz mb_rlen
        stz mb_rlen+1
        stz mb_carderr
        lda curop
        jsr send
        bcs tr_out
tr_wait:
        jsr read_header
        bcs tr_out
        lda mb_rop
        cmp expect
        beq tr_reply
        cmp #EV_ERROR
        bne tr_skip
        lda mb_rlen+1
        bne tr_error
        lda mb_rlen
        cmp #2
        bcc tr_skip
tr_error:                       ; ERROR: socket, code, message
        jsr get_byte
        bcs tr_out
        sta sock
        jsr get_byte
        bcs tr_out
        sta code
        sec
        lda mb_rlen
        sbc #2
        sta mb_rlen
        lda mb_rlen+1
        sbc #0
        sta mb_rlen+1
        jsr drop_frame
        bcs tr_out
        lda sock
        cmp #$FF                ; not tied to a socket: our command was refused
        bne tr_counted
        lda code
        sta mb_carderr
        lda #R_CARD
        sta reason
        sec
        rts
tr_skip:
        jsr drop_frame
        bcs tr_out
tr_counted:
        inc mb_events
        lda mb_events
        cmp #255                ; a card that only ever talks about something else
        bne tr_wait
        lda #R_TIMEOUT
        sta reason
        sec
tr_out: rts
tr_reply:
        jsr rx_payload
        bcs tr_out
; Carry set with R_TRUNC if the reply did not fit.
truncated:
        lda rxcap+1
        cmp mb_rlen+1
        bcc tc_yes
        bne tc_no
        lda rxcap
        cmp mb_rlen
        bcs tc_no
tc_yes: lda #R_TRUNC
        sta reason
        sec
        rts
tc_no:  clc
        rts

; One pending frame, or none (reply opcode 0): the way to take events and late replies.
op_poll:
        jsr rx_args
        bcc pl_ok
        jmp oc_bad
pl_ok:
        stz mb_rop
        stz mb_rlen
        stz mb_rlen+1
        jsr get_status
        bpl tc_no
        jsr read_header
        bcs tr_out
        jmp tr_reply

; CONTROL bit 3 (flush what we sent, reset the parser), then bit 2 (flush what is queued for
; us); SYNC moves when the parser has re-armed.
op_resync:
        jsr get_sync
        sta sync0
        lda #$08
        jsr put_ctrl
        lda #$04
        jsr put_ctrl
        lda mb_version
        cmp #4                  ; older register maps have no SYNC
        bcc tc_no
        jsr budget
rs_wait:
        jsr get_sync
        cmp sync0
        bne tc_no
        jsr tick
        bne rs_wait
        lda #R_SYNC
        sta reason
        sec
        rts

; The wait budget: mb_budget units of 65,536 polls. tick returns Z set when it is spent.
budget: stz wait0
        stz wait1
        lda mb_budget
        bne bu_set
        lda #1
bu_set: sta wait2
        rts
tick:   dec wait0
        bne ti_more
        dec wait1
        bne ti_more
        dec wait2
ti_more:
        rts

; Wait for a STATUS bit (A = mask). Carry clear when set, carry set when the budget is spent.
wait_status:
        sta mask
        jsr get_status
        and mask
        bne ws_ok
        jsr budget
ws_wait:
        jsr get_status
        and mask
        bne ws_ok
        jsr tick
        bne ws_wait
        sec
        rts
ws_ok:  clc
        rts

; One byte of a frame, waited for. A = the byte.
get_byte:
        lda #$80                ; RX_AVAIL: never pop an empty FIFO
        jsr wait_status
        bcs gb_late
        jsr get_data
        clc
        rts
gb_late:
        lda #R_TIMEOUT
        sta reason
        sec
        rts

read_header:
        jsr get_byte
        bcs rh_out
        sta mb_rop
        jsr get_byte
        bcs rh_out
        sta mb_rlen
        jsr get_byte
        bcs rh_out
        sta mb_rlen+1
        clc
rh_out: rts

; The frame A: opcode, length, payload. TX_READY is looked at before the frame and before
; each page of it; the card's FIFO holds 4 KB, more than a whole command. A2-1360: page-align
; the routine so the hot tx_loop back edge and its target stay in one page (the emitted-65C02
; gate flags a taken back edge that crosses a page; the loop is under 256 bytes).
        .align 256
send:   pha
        lda #$40
        jsr wait_status
        pla
        bcc se_first
        jmp se_full
se_first:
        jsr put_data
        lda txlen
        jsr put_data
        lda txlen+1
        jsr put_data
        lda txlen
        ora txlen+1
        bne se_payload
        jmp se_done
se_payload:
        lda txptr
        ldx txptr+1
        .repeat 8, I
        sta .ident(.sprintf("tx_l%d", I))+1
        stx .ident(.sprintf("tx_l%d", I))+2
        .endrepeat
        sta tx_lr+1
        stx tx_lr+2
        lda txlen+1
        sta pages
        beq se_rest
se_page:
        lda #$40
        jsr wait_status
        bcc se_room
        jmp se_full
se_room:
        ldy #0
tx_loop:                        ; eight bytes a turn, 32 turns a page
        .repeat 8, I
.ident(.sprintf("tx_l%d", I)):  lda $FFFF,y
.ident(.sprintf("tx_s%d", I)):  sta $C080
        iny
        .endrepeat
        bne tx_loop
        .repeat 8, I
        inc .ident(.sprintf("tx_l%d", I))+2
        .endrepeat
        inc tx_lr+2
        dec pages
        bne se_page
se_rest:
        lda txlen
        beq se_done
        ldy #0
tx_rloop:
tx_lr:  lda $FFFF,y
tx_sr:  sta $C080
        iny
        cpy txlen
        bne tx_rloop
se_done:
        clc
        rts
se_full:
        lda #R_TXFULL
        sta reason
        sec
        rts

; The mb_rlen bytes of a reply: the first min(mb_rlen, rxcap) to rxptr, the rest dropped.
; A2-1360: page-align it too, so rx_loop's two back edges do not cross a page.
        .align 256
rx_payload:
        lda mb_rlen             ; store = the smaller of the two
        sta want
        lda mb_rlen+1
        sta want+1
        lda rxcap+1
        cmp want+1
        bcc rp_cap
        bne rp_split
        lda rxcap
        cmp want
        bcs rp_split
rp_cap: lda rxcap
        sta want
        lda rxcap+1
        sta want+1
rp_split:
        sec                     ; drop = mb_rlen - store
        lda mb_rlen
        sbc want
        sta rest
        lda mb_rlen+1
        sbc want+1
        sta rest+1
rp_store:
        lda want
        ora want+1
        bne rp_more
        jmp rp_drop
rp_more:
        jsr available           ; count = queued, at most want
        bcc rp_have
        rts
rp_have:
        lda rxptr
        ldx rxptr+1
        .repeat 8, I
        sta .ident(.sprintf("rx_s%d", I))+1
        stx .ident(.sprintf("rx_s%d", I))+2
        .endrepeat
        sta rx_sr+1
        stx rx_sr+2
        lda count+1
        sta pages
        beq rp_part
        ldy #0
rx_loop:                        ; queued bytes need no poll between pops
        .repeat 8, I
.ident(.sprintf("rx_l%d", I)):  lda $C080
.ident(.sprintf("rx_s%d", I)):  sta $FFFF,y
        iny
        .endrepeat
        bne rx_loop
        .repeat 8, I
        inc .ident(.sprintf("rx_s%d", I))+2
        .endrepeat
        inc rx_sr+2
        dec pages
        bne rx_loop
rp_part:
        lda count
        beq rp_taken
        ldy #0
rx_rloop:
rx_lr:  lda $C080
rx_sr:  sta $FFFF,y
        iny
        cpy count
        bne rx_rloop
rp_taken:
        clc
        lda rxptr
        adc count
        sta rxptr
        lda rxptr+1
        adc count+1
        sta rxptr+1
        sec
        lda want
        sbc count
        sta want
        lda want+1
        sbc count+1
        sta want+1
        jmp rp_store
rp_drop:
        lda rest
        sta want
        lda rest+1
        sta want+1
        jmp discard

; Throw away a whole payload of mb_rlen bytes.
drop_frame:
        lda mb_rlen
        sta want
        lda mb_rlen+1
        sta want+1
; Pop and forget `want` bytes.
discard:
        lda want
        ora want+1
        beq dc_done
        jsr available
        bcs dc_out
        sec                     ; want -= count
        lda want
        sbc count
        sta want
        lda want+1
        sbc count+1
        sta want+1
dc_pop: lda count
        ora count+1
        beq discard
        jsr get_data
        lda count
        bne dc_low
        dec count+1
dc_low: dec count
        bra dc_pop
dc_done:
        clc
dc_out: rts

; count = the bytes queued for us, at most `want` (which is not 0); waits for the first.
available:
        stz tries
av_try: jsr get_rxlo            ; reading RXLO latches RXHI
        sta count
        jsr get_rxhi
        sta count+1
        ora count
        bne av_some
        inc tries               ; STATUS says so and the count says not: give up in time
        beq av_late
        lda #$80
        jsr wait_status
        bcc av_try
av_late:
        lda #R_TIMEOUT
        sta reason
        sec
        rts
av_some:
        lda want+1
        cmp count+1
        bcc av_want
        bne av_ok
        lda want
        cmp count
        bcs av_ok
av_want:
        lda want
        sta count
        lda want+1
        sta count+1
av_ok:  clc
        rts

msg_ok: .byte "CoGS slot "
msg_slot: .byte "0 fw "
msg_fw: .res 8, 0               ; "255.255" and a NUL
msg_mute: .byte "CoGS slot "
msg_mute_slot: .byte "0, no reply", 0
msg_none: .byte "no CoGS found", 0

version: .byte 0
scan:    .byte 0
hundreds: .byte 0
operation: .byte 0
err:     .byte 0
curop:   .byte 0
expect:  .byte 0
sock:    .byte 0
code:    .byte 0
tmp:     .byte 0
mask:    .byte 0
tries:   .byte 0
sync0:   .byte 0
dirty:   .byte 0
pages:   .byte 0
wait0:   .byte 0
wait1:   .byte 0
wait2:   .byte 0
count:   .word 0
want:    .word 0
rest:    .word 0
blen:    .word 0
txlen:   .word 0
txptr:   .word 0
rxptr:   .word 0
rxcap:   .word 0

; The mailbox (cogs-abi.md).
mailbox:    .byte 0             ; 0  slot, 0 if absent
reason:     .byte 0             ; 1  why the last call failed
mb_version: .byte 0             ; 2  the VERSION register
mb_fwmaj:   .byte 0             ; 3  PING: firmware major,
mb_fwmin:   .byte 0             ; 4  minor,
mb_proto:   .byte 0             ; 5  protocol
mb_caps:    .byte 0             ; 6  and capability bits
mb_op:      .byte 0             ; 7  command opcode
mb_expect:  .byte 0             ; 8  reply opcode to wait for; 0: the command's own, bit 7 set
mb_txlen:   .word 0             ; 9  payload bytes to send, 0..2048
mb_txbuf:   .word 0             ; 11
mb_rxbuf:   .word 0             ; 13
mb_rxcap:   .word 0             ; 15
mb_rop:     .byte 0             ; 17 opcode of the frame received, 0: none
mb_rlen:    .word 0             ; 18 its whole payload length
mb_events:  .byte 0             ; 20 frames skipped while waiting
mb_budget:  .byte 1             ; 21 wait budget, units of 65,536 polls
mb_carderr: .byte 0             ; 22 the code of an R_CARD refusal
mb_status:  .byte 0             ; 23 STATUS, from operation 4
drv_end:
