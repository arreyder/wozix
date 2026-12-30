; Reversible 9600 -> 19200 negotiation for the diskless foreground monitor.
; Old UART settings remain saved in oldcmd/oldctrl until Applesoft resumes.
        .segment "CODE"

RATE_CMD = $0E
RATE_19200 = $1F
RATE_PENDING_BLOCKS = 5        ; about 6.4 seconds of polling, even with noise

rate_init:
        lda #0
        sta rate_state
        sta rate_change
        rts

; Call after the last byte is queued at the old rate. TDRE indicates that
; only the shift register may still be busy. The delay also gives the FTDI
; and host time to deliver the ACK and switch rates.
rate_start:
        lda #0
        sta rate_change
        lda #$10
        sta waitmask
        lda #TX_BLOCKS
        jsr ready
        ldy #48                ; ~60 ms
        jsr rate_guard
.ifdef HIGHSPEED
        lda rate_target        ; $1F or $10 (hs.inc, prepare v2)
.else
        lda #RATE_19200
.endif
        sta ACIA_CTRL
        lda ACIA_DATA
        lda #0
        sta havelast
        sta rstate
        sta ratelo
        sta ratemid
        lda #RATE_PENDING_BLOCKS
        sta ratehi
        lda #1
        sta rate_state
.ifdef HIGHSPEED
        jsr hs_switched
        jmp rate_show
.else
        jmp top_baud
.endif

; Fixed work while switching. No unsolicited output is sent at either baud.
rate_guard:
@outer: ldx #0
@inner: dex
        bne @inner
        dey
        bne @outer
        rts

; Pending confirmation owns a persistent poll budget independent of byte
; arrival. Each attempt consumes budget, including invalid or partial input.
; Expiry returns to Applesoft and restores the saved UART configuration.
rate_rx:
@poll:  dec ratelo
        bne @status
        lda $C000
        cmp #$9B
        bne :+
        bit $C010
        jmp leave
:       dec ratemid
        bne @status
        dec ratehi
        bne @status
        jmp leave
@status:
        lda ACIA_STAT
        sta waitstat
        and #$08
        beq @poll
        rts

; Query (0), prepare with a 4-byte nonce (1), and confirm the same nonce (2).
; Replies always report command/control and their firmware values at entry.
cmd_rate:
        lda rxbuf+2
        beq @bad
        lda rxbuf+3
        beq @query
        ldx rxbuf+2
.ifdef HIGHSPEED
        cpx #7                  ; prepare v2: control and flags follow
        bne :+
        cmp #1
        beq @prepare
:
.endif
        cpx #5
        bne @bad
        cmp #1
        beq @prepare
        cmp #2
        bne @bad
        lda rate_state
        cmp #1
        bne rate_refuse
        ldx #3
@match: lda rxbuf+4,x
        cmp rate_nonce,x
        bne rate_refuse
        dex
        bpl @match
        lda #2
        sta rate_state
.ifdef HIGHSPEED
        jsr rate_show
.else
        jsr top_baud
.endif
        jmp rate_report
@prepare:
        lda rate_state
        bne rate_refuse
        lda oldctrl
        cmp #RATE
        bne rate_refuse
        lda ACIA_CTRL
        cmp #RATE
        bne rate_refuse
.ifdef HIGHSPEED
        jsr hs_prepare
        bcs rate_refuse
.endif
        ldx #3
@save:  lda rxbuf+4,x
        sta rate_nonce,x
        dex
        bpl @save
        lda #1
        sta rate_change
        jmp rate_report
@query: lda rxbuf+2
        cmp #1
        bne @bad
        lda rate_state
        cmp #1
        bne rate_report
        jmp rate_refuse
@bad:   lda #ST_BADLEN
        jmp reply

rate_refuse:
        lda #ST_UNAVAIL
        jmp reply

rate_report:
        lda ACIA_CMD
        sta txbuf+4
        lda ACIA_CTRL
        sta txbuf+5
        lda oldcmd
        sta txbuf+6
        lda oldctrl
        sta txbuf+7
        lda rate_state
        sta txbuf+8
        lda #6
        sta tlen
        lda #ST_OK
        jmp reply

        .segment "DATA"
rate_change: .res 1
rate_state:  .res 1          ; 0 = 9600, 1 = waiting at 19200, 2 = confirmed
rate_nonce:  .res 4
ratelo:      .res 1
ratemid:     .res 1
ratehi:      .res 1
