; hs.inc -- EXPERIMENTAL high-speed SSC transport for the diskless A2MON
; (HIGHSPEED builds only; requires DISKLESS, DASHBOARD, STREAMCRC and
; BAUD_SWITCH). Research, budgets and the physical qualification plan:
; docs/research/ssc-115200.md.
;
; What it adds, and only this:
;  - A byte-time engine for receive and transmit. At 115200 8N1 a
;    character lasts 10 / 115200 s = 86.8 us = 88.6 cycles of the IIe's
;    1.0205 MHz average clock. The 6551 holds one received byte, so every
;    byte must be taken before the next one completes. The loops below
;    decode escapes and fold a table-driven CRC-16/CCITT-FALSE into each
;    byte as it arrives (no per-frame CRC pass) and transmit with the CRC
;    inline. Dashboard counters are added per frame, not per byte.
;  - Baud prepare v2: cmd $0E subcommand 1 with nonce(4), control(1),
;    engine flags(1). Control $1F (19200) or $10 (baud select 0000,
;    "16x external clock": XTAL1/16 = 115200 on the SSC's 1.8432 MHz
;    crystal). The 5-byte v1 prepare still means 19200 on the old engine.
;  - Command $11: INFO (0), streamed READ (1) and dashboard REDRAW (2).
;
; Cycle counts are NMOS 6502 datasheet values. Absolute,Y and (zp),Y loads
; add one cycle on a page crossing; the CRC tables are page aligned so
; their indexed loads never cross. Counts in [brackets] are cumulative
; from the cycle the status read returns RDRF.

HS_CMD     = $11
HS_V       = 1                  ; HS command version (INFO byte)
HS_CTRL_19200  = $1F            ; 1 stop, 8 data, RCS=1, SBR=1111
HS_CTRL_115200 = $10            ; 1 stop, 8 data, RCS=1, SBR=0000
HS_ENGINE  = $01                ; flag: use the byte-time engine
HS_RTSGATE = $02                ; flag: deassert RTS around idle dashboard draws
HS_CMD_RTSOFF = $03             ; DTR on, RX IRQ off, TIC=00: RTS high
HS_GATE_QUIET = 28              ; 28 * 13 = 364 cycles = 4.1 characters at 115200
HS_CHUNK   = 247                ; data bytes per streamed READ/WRITE frame
HS_WDATA   = $12                ; streamed WRITE data frame (no reply)
HS_CREDITS = 16                 ; data frames the receiver accepts per burst
HS_CTRL_9600 = $1E              ; engine at the base rate (prepare v2)
; Receive deadline: the 6551 holds one received byte. It must be read
; before the next character completes, 88.6 cycles after RDRF when the
; sender runs back to back (MAME starts copying the next byte into the
; data register ~86 cycles after RDRF). Every path that can run while a
; byte waits is kept under ~80 cycles from RDRF to the data read.
;
; Idle tick: every 256 idle polls (256 * ~21.5 = ~5,500 cycles) the
; hunting loop calls hs_idle. Its fast path is 20 cycles. Every 256th tick
; (~1.41 M cycles = ~1.38 s) the slow path checks Escape and the watchdog
; (~40 cycles), and is deferred whenever a byte is already waiting.
HS_WD      = 20                 ; idle watchdog: 20 slow ticks of ~1.4 s = ~28-29 s (base: 28.4-28.7 s)
HS_PEND    = 5                  ; pending-confirm budget: ~7-8 s by tick phase (base: 6.7-6.8 s)
HS_TXWD    = 600                ; transmit stall bound per frame: 600 * ~4,352 cycles = ~2.6 s

        .export hs_recv, hs_rxdone, hs_serve, hs_txframe, hs_txrun, hs_txend
        .export hs_putraw, hs_read, hs_watch, hs_idle, hs_crchi, hs_crclo
        .export hs_active, hs_flags, rate_target, rxbuf, txbuf, served, leave, hs_wactive

        .segment "CODE"

hs_init:
        lda #0
        sta hs_active
        sta hs_wactive          ; no data frame is stored without a WBEGIN
        sta hs_flags
        sta hs_nframes
        sta hs_nframes+1
        sta hs_nerr
        sta hs_nerr+1
        lda #HS_CTRL_19200
        sta rate_target
        rts

; Prepare v1 (LEN 5) means 19200 on the old engine. Prepare v2 (LEN 7)
; carries control and engine flags after the nonce. C set = refused.
hs_prepare:
        lda #HS_CTRL_19200
        ldx #0
        ldy rxbuf+2
        cpy #7
        bne @set
        lda rxbuf+9
        and #HS_ENGINE|HS_RTSGATE
        tax
        lda rxbuf+8
        cmp #HS_CTRL_19200
        beq @set
        cmp #HS_CTRL_115200
        beq @set
        cmp #HS_CTRL_9600       ; engine without a rate change
        beq @set
        sec
        rts
@set:   sta rate_target
        stx hs_flags
        clc
        rts

; Called by rate_start after the control register changed.
hs_switched:
        lda #0
        sta hs_active
        sta hs_wactive          ; a rate change ends any streamed WRITE
        lda rate_target
        cmp #HS_CTRL_115200
        bne :+
        lda #HS_ENGINE          ; 115200 is only usable with the engine
        ora hs_flags
        sta hs_flags
:       lda hs_flags
        and #HS_ENGINE
        sta hs_active
        lda #HS_PEND            ; persistent budget while confirmation pends
        sta hs_pend
        rts

; Row 1 baud label (A2TOP) for the active rate.
rate_show:
        jsr top_baud
; Row 1 baud field: top_baud prints " 9600 " or "19200 "; overwrite the
; same six cells when the active rate is 115200.
hs_label:
        lda top_enabled
        beq @done
        lda rate_state
        beq @done
        ldx #0                  ; "115200"
        lda rate_target
        cmp #HS_CTRL_115200
        beq @go
        ldx #6                  ; " 9600 " (engine at the base rate)
        cmp #HS_CTRL_9600
        bne @done
@go:    ldy #0
@l:     lda hs_115200,x
        ora #$80
        sta $048C,y
        inx
        iny
        cpy #6
        bne @l
@done:  rts

; --------------------------------------------------------------- serve
; Replaces serve's per-byte path while hs_active. Receives one complete,
; CRC-valid request, executes or replays it and returns to served.
hs_serve:
        lda #HS_WD
        sta hs_wd
        lda #0                  ; first idle tick only after 256 polls: the
        sta hs_tick             ; reply's last two characters have drained
        jsr hs_recv
        inc hs_nframes
        bne :+
        inc hs_nframes+1
:       jsr handle
        jmp served

; hs_recv: hunt for $7E, then receive SEQ CMD LEN PAYLOAD CRCLO CRCHI.
; Exit: frame in rxbuf, rlen = LEN+5, crc = CRC16(SEQ..PAYLOAD) and equal
; to the trailer. Bad length, bad CRC and UART errors are counted and the
; receiver hunts again. Watchdog expiry and Escape leave to Applesoft.
; Status test: SY6551 error bits (PE, FE, OVRN) are "cleared automatically
; after a read of RDR and the next error-free receipt of data" (Synertek
; data book, status register). After a framing error with no further
; byte, FE stays set while RDRF is clear, so only RDRF means "a byte is
; waiting": status & $0F = $08 is a clean byte, $09-$0F a byte with
; errors, $01-$07 a stale error flag with nothing to read (idle). MAME
; clears the flags on every data read and cannot show this; the physical
; card did (a truncated frame sent partly at the wrong rate spun the
; first version of this loop forever).
hs_recv:
        jmp @hunt               ; 3   (once per frame; keeps stubs in range)
@hnot:  bcs @herr               ; 2   RDRF with PE/FE/OVRN
        dec hs_tick             ; 5   no byte (maybe a stale error flag)
        bne @hunt               ; 3
        jsr hs_idle
        jmp @hunt
; Between frames an overrun only means an earlier byte was lost; the byte
; read now is valid. If it is a flag, start the frame. This is the
; designed fate of the guard flag after a data frame: on the physical
; SY6551 a late guard read reports OVRN (MAME clears it silently), and
; discarding the following start flag used to lose the frame.
@herr:  tax
        lda ACIA_DATA
        cpx #$0C                ; RDRF + OVRN only: data valid
        bne @hbadb
        cmp #$7E
        bne @hbadb
        inc hs_novrh            ; benign: a flag was overrun by a flag
        bne :+
        inc hs_novrh+1
:       jmp @start
@hbadb: txa
        jsr hs_uarterr2         ; count a real error (byte already read)
@hunt:  lda ACIA_STAT           ; 4
        and #$0F                ; 2   RDRF + OVRN/FE/PE
        cmp #$08                ; 2
        bne @hnot               ; 2/3
        lda ACIA_DATA           ; 4   [14]
        cmp #$7E                ; 2
        bne @hunt               ; 2/3 noise between frames is ignored
@start: ldy #$FF                ; 2   a raw $7E always (re)starts a frame
        sty crc                 ; 3   CRC init $FFFF
        sty crc+1               ; 3
        sty hs_body             ; 4   hash everything until LEN is known
        iny                     ; 2   Y = 0
        sty hs_esc              ; 4
        sty hs_isdata           ; 4
        lda #3                  ; 2
        sta hs_end              ; 4   first stop: after SEQ CMD LEN [46 from $7E]
@poll:  lda ACIA_STAT           ; 4
        and #$0F                ; 2
        cmp #$08                ; 2
        bne @bnot               ; 2/3
        lda ACIA_DATA           ; 4   [14]
        cmp #$7E                ; 2
        beq @start              ; 2
        cmp #$7D                ; 2
        beq @esc                ; 2   [22]
@store: sta rxbuf,y             ; 5   [27]
        cpy hs_body             ; 4
        bcs @trail              ; 2   [33] CRC trailer bytes are not hashed
        eor crc+1               ; 3   table CRC-16/CCITT-FALSE, MSB first:
        tax                     ; 2     i = hi ^ b
        lda crc                 ; 3     hi = lo ^ T_hi[i]
        eor hs_crchi,x          ; 4
        sta crc+1               ; 3
        lda hs_crclo,x          ; 4     lo = T_lo[i]
        sta crc                 ; 3   [55]
@trail: iny                     ; 2
        cpy hs_end              ; 4
        bne @poll               ; 3   [64] per body byte, then <=21 waiting
        cpy #3                  ; 2   reached a stop: LEN, data header or end
        beq @len                ; 2/3
        cpy #5                  ; 2
        bne @fend               ; 2
        lda rxbuf+2             ; 4   a stop at 5 with LEN >= 4 can only be
        cmp #4                  ; 2   the data-frame header stop set by @len,
        bcc @fend               ; 2   reached through the generic loop after
        clc                     ;     an escaped offset byte: the running
        adc rxbuf+3             ;     header sum was not kept, recompute it
        clc                     ;     (an escape gave a character of slack)
        adc rxbuf+4
        clc
        adc #$5A
        sta hs_hsum
        jmp @hdr
@fend:  jmp hs_rxdone
@esc:   inc hs_esc              ; 6   [30]
@e1:    lda ACIA_STAT           ; 4
        and #$0F                ; 2
        cmp #$08                ; 2
        bne @enot               ; 2/3
        lda ACIA_DATA           ; 4   [14]
        cmp #$7E                ; 2   even after $7D, a raw $7E restarts
        bne @unesc              ; 3
        jmp @start
@unesc: eor #$20                ; 2
        jmp @store              ; 3   [24], then 64-22 more = 66 total
; Idle iterations cost 4+2+2+3+2+5+3 = 21 cycles (+1 per page-crossing
; branch), so a byte that arrives just after a status read is seen at
; most ~22 cycles late. Every 256 idle iterations (~5,400 cycles) the
; slow bookkeeping runs (~20 cycles, or a gated dashboard field while
; hunting). Stubs sit mid-routine so every branch stays in range.
@bnot:  bcs @berr
        dec hs_tick
        bne @poll
        jsr hs_watch
        jmp @poll
@enot:  bcs @berr
        dec hs_tick
        bne @e1
        jsr hs_watch
        jmp @e1
@berr:  jsr hs_uarterr          ; overrun/framing: the frame is lost
        jmp @hunt
; LEN byte stored: [64] + 28 = 92 cycles for this one byte. The overshoot
; of ~4 cycles is absorbed by the next byte's slack (deadline ~80 cycles
; after its RDRF; every later body byte takes 64 of 88.6).
@len:   lda rxbuf+2             ; 4
        cmp #MAXLEN+1           ; 2
        bcs @badlen             ; 2
        adc #3                  ; 2   C clear: SEQ CMD LEN, no trailer
        sta hs_body             ; 4
        adc #2                  ; 2
        sta hs_end              ; 4
        ldx hs_wactive          ; 4   streamed WRITE accepting data frames?
        beq @lgo                ; 2/3 (+7 cycles per frame otherwise)
        ldx rxbuf+1             ; 4
        cpx #HS_WDATA           ; 2
        bne @lgo                ; 2
        cmp #4+5                ; 2   A = LEN+5: offset(2) pad(1) data(>= 1)
        bcc @lgo                ; 2
        adc #$5A-5-1            ; 2   C set: header sum seed = LEN + $5A
        sta hs_hsum             ; 4
        lda #5                  ; 2
        sta hs_end              ; 4   stop after the offset bytes
        jmp @hpoll              ; 3   [53 after the LEN byte's 64]
@lgo:   jmp @poll               ; 3
@badlen:
        jmp hs_rxbad

; ---- streamed WRITE data frame: SEQ $12 LEN offlo offhi pad data[LEN-3]
; @hpoll receives the two offset bytes (Y = 3, 4) like @poll and falls
; straight into @hdr at Y = 5. @hdr first takes the pad byte (neither
; stored nor hashed; the host leaves it out of the CRC), then validates
; offset + (LEN-3) <= hs_wlen BEFORE any data byte is stored. Reading the
; pad first leaves the bounds work one whole character of slack: from the
; pad's read to the first data read is 70 cycles on the fast path (offset
; high < hs_lim = high byte of wlen - 247) and ~115 on the exact path
; (about two frames per transfer), against 88.6 + ~80.
@hnot2: bcs @perrj              ; stops at Y = 5 and comes to @hdr
        dec hs_tick
        bne @hpoll
        jsr hs_watch
        jmp @hpoll
@perrj: jmp @perr
@hpoll: lda ACIA_STAT           ; 4
        and #$0F                ; 2
        cmp #$08                ; 2
        bne @hnot2              ; 2/3
        lda ACIA_DATA           ; 4   [14]
        cmp #$7E                ; 2
        beq @hrst               ; 2
        cmp #$7D                ; 2
        beq @hesc               ; 2   [22]
        sta rxbuf,y             ; 5
        tax                     ; 2   header sum (checked against the pad)
        clc                     ; 2
        adc hs_hsum             ; 4
        sta hs_hsum             ; 4
        txa                     ; 2
        eor crc+1               ; 3
        tax                     ; 2
        lda crc                 ; 3
        eor hs_crchi,x          ; 4
        sta crc+1               ; 3
        lda hs_crclo,x          ; 4
        sta crc                 ; 3   [63]
        iny                     ; 2
        cpy #5                  ; 2
        bne @hpoll              ; 3   [70]
@hdr:   lda ACIA_STAT           ; 4   the pad byte
        and #$0F                ; 2
        cmp #$08                ; 2
        bne @pnot               ; 2
        lda ACIA_DATA           ; 4   [14]
        cmp #$7E                ; 2   a raw $7E still restarts
        beq @hrst               ; 2
        cmp #$7D                ; 2   the pad is escaped when it equals
        beq @hpesc              ; 2   $7D/$7E (one frame in 128)
; Header check: the pad byte must equal LEN + offlo + offhi + $5A. The
; CRC is only known after the data is stored, so a header damaged on the
; line (a bit error, or a lost byte that shifts the header) would scatter
; its data inside the validated range before being rejected. Physical
; trials hit exactly that once; this drops such frames before any store
; (a random header passes with probability 1/256; VERIFY catches the rest).
@hcmp:  cmp hs_hsum             ; 4   running sum from @len and @hpoll
        bne @hchk               ; 2   [28]
        lda rxbuf+4             ; 4
        cmp hs_lim              ; 4
        bcs @hslow              ; 2   [34]
@hok:   lda hs_wb6              ; 4   ptr = base - 6 + offset, so data at
        clc                     ; 2   index Y = 6.. lands at base + offset
        adc rxbuf+3             ; 4
        sta ptr                 ; 3
        lda hs_wb6+1            ; 4
        adc rxbuf+4             ; 4
        sta ptr+1               ; 3
        lda hs_body             ; 4   next stop: first CRC trailer byte
        sta hs_end              ; 4
        inc hs_isdata           ; 6
        ldy #6                  ; 2
        jmp @dpoll              ; 3   [79]
@hrst:  jmp @start
@hchk:  inc hs_wbound           ; refused before any store
        jmp @hunt
@hesc:  jmp @esc                ; escaped offset byte: the generic loop
@pnot:  bcs @perr
        dec hs_tick
        bne @hdr
        jsr hs_watch
        jmp @hdr
@perr:  jsr hs_uarterr
        jmp @hunt
; Exact check near the end of the range.
@hslow: lda rxbuf+2
        sec
        sbc #3                  ; data length
        clc
        adc rxbuf+3
        tax
        lda rxbuf+4
        adc #0
        bcs @hbad               ; past $FFFF
        cmp hs_wlen+1
        bcc @hok
        bne @hbad
        cpx hs_wlen
        bcc @hok
        beq @hok
@hbad:  inc hs_wbound           ; nothing was written: count and hunt
        jmp @hunt
; Escaped pad: the escape bought a whole character, so the bounds work
; that follows keeps its slack.
@hpesc: inc hs_esc
@hpe1:  lda ACIA_STAT
        and #$0F
        cmp #$08
        bne @hpenot
        lda ACIA_DATA
        cmp #$7E                ; even after $7D, a raw $7E restarts
        bne :+
        jmp @start
:       eor #$20
        jmp @hcmp
@hpenot: bcc :+
        jsr hs_uarterr
        jmp @hunt
:
        dec hs_tick
        bne @hpe1
        jsr hs_watch
        jmp @hpe1

; Direct loop: like @poll, but data goes to (ptr),y. 14 + 8 + 6 + 22 + 9
; = 59 cycles per byte.
@dpoll: lda ACIA_STAT           ; 4
        and #$0F                ; 2
        cmp #$08                ; 2
        bne @dnot               ; 2/3
        lda ACIA_DATA           ; 4   [14]
        cmp #$7E                ; 2
        beq @drst               ; 2
        cmp #$7D                ; 2
        beq @desc               ; 2   [22]
@dstore: sta (ptr),y            ; 6   [28]
        eor crc+1               ; 3
        tax                     ; 2
        lda crc                 ; 3
        eor hs_crchi,x          ; 4
        sta crc+1               ; 3
        lda hs_crclo,x          ; 4
        sta crc                 ; 3   [50]
        iny                     ; 2
        cpy hs_end              ; 4
        bne @dpoll              ; 3   [59]
        lda hs_body             ; 4   the CRC trailer goes to rxbuf
        clc                     ; 2   (generic loop, stop at the frame end)
        adc #2                  ; 2
        sta hs_end              ; 4
        jmp @poll               ; 3
@drst:  jmp @start
@dnot:  bcs @derr
        dec hs_tick
        bne @dpoll
        jsr hs_watch
        jmp @dpoll
@derr:  jsr hs_uarterr          ; the frame is lost; memory in its range
        jmp @hunt               ; may hold partial data (host resends)
@desc:  inc hs_esc
@de1:   lda ACIA_STAT
        and #$0F
        cmp #$08
        bne @denot
        lda ACIA_DATA
        cmp #$7E
        beq @drst
        eor #$20
        jmp @dstore
@denot: bcs @derr
        dec hs_tick
        bne @de1
        jsr hs_watch
        jmp @de1

; Frame end (Y = LEN+5): check the trailer, count raw bytes, return to
; hs_serve. A bad trailer counts and hunts again.
hs_rxdone:
        sty rlen
        lda hs_isdata
        beq :+
        jmp hs_wdone
:
        lda crc
        cmp rxbuf-2,y
        bne hs_rxbad
        lda crc+1
        cmp rxbuf-1,y
        bne hs_rxbad
        lda hs_esc              ; raw bytes = $7E + rlen + escapes (<= 511)
        clc
        adc rlen
        bcc @c1
        topinc top_rx+1, 3
@c1:    clc
        adc #1
        bcc @c2
        topinc top_rx+1, 3
@c2:    sta cnt
        topadd top_rx
        rts
hs_rxbad:
        topinc top_crc, 2
        inc hs_nerr
        bne :+
        inc hs_nerr+1
:       inc nbad
        bne :+
        inc nbad+1
:       jmp hs_recv

; Data frame end (~45 cycles; the next frame's $7E arrives 88.6 cycles
; after the last trailer byte): record a CRC-good offset for WACK, count
; a bad one. No reply. Bytes are added to A2TOP at WACK time.
hs_wdone:
        lda crc
        cmp rxbuf-2,y
        bne @bad
        lda crc+1
        cmp rxbuf-1,y
        bne @bad
        ldx hs_ngood
        cpx #HS_CREDITS
        bcs @full               ; beyond the credit: written, not reported
        lda rxbuf+3
        sta hs_goodlo,x
        lda rxbuf+4
        sta hs_goodhi,x
        inc hs_ngood
@full:  lda rlen                ; A2TOP RX bytes (escapes not counted);
        clc                     ; the guard flag covers these cycles
        adc hs_wrx
        sta hs_wrx
        bcc :+
        inc hs_wrx+1
:       jmp hs_recv
@bad:   inc hs_wbad
        jmp hs_recv

; A UART error status: read the data register to clear RDRF and count.
hs_uarterr:
        tax
        lda ACIA_DATA
        txa
hs_uarterr2:                    ; A = status, data already read
        tax
        topinc top_uart, 2
        txa
        and #$04
        beq @n
        topinc top_overrun, 2
@n:     inc nbad
        bne :+
        inc nbad+1
:       rts

; Between frames: (opt-in) one RTS-gated field, then the watchdog tick.
; A waiting byte always wins: return to hs_recv at once.
hs_idle:
        lda hs_flags            ; 4
        and #HS_RTSGATE         ; 2
        beq hs_watch            ; 3
        lda top_enabled
        beq hs_watch
        lda ACIA_STAT           ; a frame is starting: no draw now
        and #$08
        bne @done
        lda #HS_CMD_RTSOFF      ; host CTS off: a correctly configured
        sta ACIA_CMD            ; sender stops at a character boundary
; A character may already be on the wire, and a USB adapter may send a
; few more after CTS drops. Draw only after the line has been quiet for
; HS_GATE_QUIET polls of 13 cycles; any arrival cancels this draw and
; returns at once (RDRF to data read: <= 13 + 6 + 6 + 3 + 16 = 44 cycles).
        ldx #HS_GATE_QUIET
@quiet: lda ACIA_STAT           ; 4
        and #$08                ; 2
        bne @abort              ; 2
        dex                     ; 2
        bne @quiet              ; 3
        jsr top_tick            ; one field, 338-651 cycles, line held
        lda #$0B                ; RTS low: the next character needs a full
        sta ACIA_CMD            ; character time (88 cycles) to arrive
        jmp hs_watch
@abort: lda #$0B
        sta ACIA_CMD
@done:  rts

; Watchdog tick: 6 + 2 + 6 = 14 cycles (+6 JSR) on 255 of 256 calls.
hs_watch:
        dec hs_wdlo             ; 6
        beq @slow               ; 2
        rts                     ; 6
@slow:  lda ACIA_STAT           ; a byte is waiting: try again next tick
        and #$08
        beq @go
        inc hs_wdlo
        rts
@go:    lda $C000               ; local Escape
        cmp #$9B
        bne @dog
        bit $C010
        jmp leave
; While confirmation is pending the budget is persistent (like rate_rx);
; otherwise it restarts with each complete frame (hs_serve).
@dog:   lda rate_state
        cmp #1
        beq @pend
        dec hs_wd
        beq @out
        rts
@pend:  dec hs_pend
        beq @out
        rts
@out:   jmp leave

; -------------------------------------------------------------- transmit
; hs_txframe: send txbuf (txbuf[2] = len) as one v1 frame.
hs_txframe:
        lda #<txbuf
        sta hs_src
        lda #>txbuf
        sta hs_src+1
        lda txbuf+2
        clc
        adc #3
        sta cnt
        jsr hs_txbegin
        jsr hs_txrun
        jmp hs_txend

; Frame start: $7E, CRC init, counters.
hs_txbegin:
        lda #0
.ifdef NATIVE_IPV4
        sta hs_tick             ; IP/TCP dispatch used this byte as a checksum bound
.endif
        sta hs_esc
        lda #<HS_TXWD
        sta hs_txwd
        lda #>HS_TXWD
        sta hs_txwd+1
        lda #$FF
        sta crc
        sta crc+1
        lda #$7E
        jmp hs_putraw

; Send cnt bytes from (hs_src),y starting at Y = 0, hashing each.
; Per byte: 32 (load + CRC) + 6 (JSR) + 9 (escape test) + 26 (TDRE,
; store, RTS) + 8 (loop) = 81 cycles < 88.6, so the transmitter never
; idles between characters. The TDRE wait absorbs the remainder.
hs_txrun:
        ldy #0
@l:     lda (hs_src),y          ; 5
        eor crc+1               ; 3
        tax                     ; 2
        lda crc                 ; 3
        eor hs_crchi,x          ; 4
        sta crc+1               ; 3
        lda hs_crclo,x          ; 4
        sta crc                 ; 3
        lda (hs_src),y          ; 5   [32]
        jsr hs_putesc           ; 6+9+26
        iny                     ; 2
        cpy cnt                 ; 3
        bne @l                  ; 3
        rts

; Frame end: CRC low, CRC high, then add raw bytes to the TX counter.
hs_txend:
        lda crc
        jsr hs_putesc
        lda crc+1
        jsr hs_putesc
        lda cnt
        clc
        adc #3                  ; $7E + two CRC bytes
        bcc @c1
        topinc top_tx+1, 3
@c1:    clc
        adc hs_esc
        bcc @c2
        topinc top_tx+1, 3
@c2:    sta cnt
        topadd top_tx
        rts

hs_putesc:
        cmp #$7E                ; 2
        beq @e                  ; 2
        cmp #$7D                ; 2
        bne hs_putraw           ; 3
@e:     inc hs_esc
        pha
        lda #$7D
        jsr hs_putraw
        pla
        eor #$20
hs_putraw:
        sta hs_txb              ; 4
@w:     lda ACIA_STAT           ; 4
        and #$10                ; 2   TDRE (SY6551: reliable; see research)
        beq @wait               ; 2
        lda hs_txb              ; 4
        sta ACIA_DATA           ; 4
        rts                     ; 6
; The peer may hold CTS (the 6551 then stops transmitting). Bound the wait
; per frame and return to Applesoft like the base build's TX_BLOCKS.
@wait:  dec hs_tick
        bne @w
        jsr hs_txwatch
        jmp @w
hs_txwatch:
        lda $C000
        cmp #$9B
        bne :+
        bit $C010
        jmp leave
:       lda hs_txwd
        bne :+
        dec hs_txwd+1
:       dec hs_txwd
        lda hs_txwd
        ora hs_txwd+1
        bne :+
        jmp leave
:       rts

; ---------------------------------------------------------------- $11
; READ/VERIFY range: rxbuf+4 addr(2) len(2, >= 1) flags(1), LEN 6.
; Out: ptr = addr, hs_left = len, endlo/hi = last address; C set and
; A = status when refused (wrap, zero length, I/O without flag bit 0).
hs_range:
        lda rxbuf+2
        cmp #6
        bne @badlen
        lda rxbuf+4
        sta ptr
        lda rxbuf+5
        sta ptr+1
        lda rxbuf+6
        sta hs_left
        lda rxbuf+7
        sta hs_left+1
        ora hs_left
        beq @badlen
        lda hs_left
        sec
        sbc #1
        sta endlo
        lda hs_left+1
        sbc #0
        sta endhi
        lda endlo
        clc
        adc ptr
        sta endlo
        lda endhi
        adc ptr+1
        sta endhi
        bcs @badlen
        lda rxbuf+8
        and #1
        bne @ok                 ; allow_io
        lda ptr+1               ; overlap with $C000-$CFFF?
        cmp #$D0
        bcs @ok
        lda endhi
        cmp #$C0
        bcc @ok
        lda #ST_IOPROT
        sec
        rts
@badlen:
        lda #ST_BADLEN
        sec
        rts
@ok:    clc
        rts

cmd_hs:
        lda rxbuf+2
        beq @bad
        lda rxbuf+3
        bne :+
        jmp hs_info
:       cmp #1
        beq hs_read_j
        cmp #2
        bne :+
        jmp hs_redraw
:       cmp #3
        beq @wb
        cmp #4
        beq @wa
        cmp #5
        beq @we
        cmp #6
        beq @vf
.ifndef TCP_STREAM
        cmp #HS_DECOMP
        beq @dc
.endif
@bad:   lda #ST_BADLEN
        jmp reply
@wb:    jmp hs_wbegin
@wa:    jmp hs_wack
@we:    jmp hs_wend
@vf:    jmp hs_verify
.ifndef TCP_STREAM
@dc:    jmp hs_decomp
.endif
hs_read_j:
        jmp hs_read

; INFO -> version, engine active, flags, target control, active control,
;         frames (16), CRC/length errors (16), image size (16),
;         benign between-frame overruns (16)
hs_info:
        lda rxbuf+2
        cmp #1
        bne @bad
        lda #HS_V
        sta txbuf+4
        lda hs_active
        sta txbuf+5
        lda hs_flags
        sta txbuf+6
        lda rate_target
        sta txbuf+7
        lda ACIA_CTRL
        sta txbuf+8
        lda hs_nframes
        sta txbuf+9
        lda hs_nframes+1
        sta txbuf+10
        lda hs_nerr
        sta txbuf+11
        lda hs_nerr+1
        sta txbuf+12
        lda #<(mon_end-start)
        sta txbuf+13
        lda #>(mon_end-start)
        sta txbuf+14
        lda hs_novrh            ; benign between-frame overruns (v1: absent)
        sta txbuf+15
        lda hs_novrh+1
        sta txbuf+16
        lda #14
        sta tlen
        lda #ST_OK
        jmp reply
@bad:   lda #ST_BADLEN
        jmp reply

; REDRAW: paint every dashboard field now. The host is waiting for this
; reply, so the line is quiet while the 338-651 cycle field draws run.
hs_redraw:
        lda rxbuf+2
        cmp #1
        bne @bad
        lda top_enabled
        beq @off
        lda #0
        sta top_index
@f:     jsr top_tick
        lda top_index
        cmp #top_fields_end-top_fields
        bcc @f
        jsr top_baud
        jsr hs_label
        lda #ST_OK
        jmp reply
@off:   lda #ST_UNAVAIL
        jmp reply
@bad:   lda #ST_BADLEN
        jmp reply

; READ addr(2) len(2, 1-65535 or 0 = 65536 refused) flags(1): reply with
; consecutive frames [status 0][offset lo hi][data <= 247] for the whole
; range, back to back. The final frame is the normal cached reply, so a
; retried request with the same SEQ replays only that frame; the host
; asks again with a new SEQ for any missing offsets instead.
hs_read:
        jsr hs_range
        bcc @range
        jmp reply
@range: lda #0
        sta hs_off
        sta hs_off+1
@frame: lda hs_left+1           ; chunk = min(left, HS_CHUNK)
        bne @full
        lda hs_left
        cmp #HS_CHUNK+1
        bcc @part
@full:  lda #HS_CHUNK
@part:  sta hs_n
        clc
        adc #3                  ; status + offset
        sta txbuf+2
        lda #ST_OK
        sta txbuf+3
        lda hs_off
        sta txbuf+4
        lda hs_off+1
        sta txbuf+5
        lda #<txbuf
        sta hs_src
        lda #>txbuf
        sta hs_src+1
        lda hs_n
        cmp hs_left
        bne @mid
        lda hs_left+1
        bne @mid
; Last frame: copy the chunk into txbuf BEFORE sending, so it is also the
; cached reply for a same-SEQ retry. Copying after the final byte would
; keep the CPU away from the UART just as the host's next request can
; arrive (3,200 cycles = 36 characters at 115200).
        ldy #0
@c:     lda (ptr),y
        sta txbuf+6,y
        iny
        cpy hs_n
        bne @c
        lda hs_n
        clc
        adc #6
        sta cnt
        jsr hs_txbegin
        jsr hs_txrun            ; header and data from txbuf
        jsr hs_txend            ; counts cnt + 3 + escapes
        lda hs_n
        sta cnt
        topadd top_reads
        lda hs_n
        clc
        adc #3
        sta tlen
        pla                     ; drop handle's return: the frame is out
        pla
        rts                     ; back to served (via hs_serve/serve)
; Middle frames: header from txbuf, data straight from memory.
@mid:   lda #6
        sta cnt
        jsr hs_txbegin
        jsr hs_txrun
        lda ptr
        sta hs_src
        lda ptr+1
        sta hs_src+1
        lda hs_n
        sta cnt
        jsr hs_txrun
        lda hs_n                ; hs_txend counts cnt + 3 + escapes
        clc
        adc #6
        sta cnt
        jsr hs_txend
        lda hs_n
        sta cnt
        topadd top_reads
        lda ptr
        clc
        adc hs_n
        sta ptr
        bcc :+
        inc ptr+1
:       lda hs_off
        clc
        adc hs_n
        sta hs_off
        bcc :+
        inc hs_off+1
:       lda hs_left
        sec
        sbc hs_n
        sta hs_left
        bcs :+
        dec hs_left+1
:       jmp @frame

; WBEGIN addr(2) len(2): open a streamed WRITE into [addr, addr+len).
; The range must lie in $0200-$BFFF and miss the monitor image (code,
; data, buffers and dashboard backup); no I/O. Reply: credits (data
; frames per burst), chunk (data bytes per frame), guard flags (extra
; raw $7E bytes the host sends after each data frame). Data frames: SEQ
; $12 LEN offlo offhi pad data. The guard covers the end-of-frame work
; (CRC compare, offset record, back to hunting: ~110 cycles after the
; last CRC byte): without it the next frame's $7E must be read within
; ~170 cycles, and MAME showed it overwritten at ~180, silently (the data
; read clears OVRN). With one guard, losing that flag is harmless.
HS_GUARD = 1
hs_wbegin:
        lda hs_active           ; data frames need the byte-time engine
        bne :+                  ; (physical lesson: a 19200 session on the
        lda #ST_UNAVAIL         ; old engine turned every frame into a CRC
        jmp reply               ; failure)
:       lda rxbuf+2
        cmp #5
        bne @badlen
        lda rxbuf+4
        sta ptr
        lda rxbuf+5
        sta ptr+1
        lda rxbuf+6
        sta hs_wlen
        lda rxbuf+7
        sta hs_wlen+1
        ora hs_wlen
        beq @badlen
        lda hs_wlen             ; end = addr + len - 1
        sec
        sbc #1
        sta endlo
        lda hs_wlen+1
        sbc #0
        sta endhi
        lda endlo
        clc
        adc ptr
        sta endlo
        lda endhi
        adc ptr+1
        sta endhi
        bcs @badlen
        lda ptr+1
        cmp #2
        bcc @self               ; zero page and stack
        lda endhi
        cmp #$C0
        bcs @io                 ; I/O, ROM, language card
        lda ptr                 ; addr >= mon_end: clear of the monitor
        cmp #<mon_end
        lda ptr+1
        sbc #>mon_end
        bcs @ok
        lda endlo               ; end < start: clear of the monitor
        cmp #<start
        lda endhi
        sbc #>start
        bcc @ok
@self:  lda #ST_SELF
        jmp reply
@io:    lda #ST_IOPROT
        jmp reply
@badlen:
        lda #ST_BADLEN
        jmp reply
@ok:    lda ptr                 ; hs_wb6 = addr - 6
        sec
        sbc #6
        sta hs_wb6
        lda ptr+1
        sbc #0
        sta hs_wb6+1
        lda hs_wlen             ; hs_lim = high byte of len - 247, or 0
        sec
        sbc #HS_CHUNK
        lda hs_wlen+1
        sbc #0
        bcs :+
        lda #0
:       sta hs_lim
        lda #0
        sta hs_ngood
        sta hs_wbad
        sta hs_wbound
        sta hs_wrx
        sta hs_wrx+1
        sta hs_wgood
        sta hs_wgood+1
        sta hs_wbadt
        sta hs_wbadt+1
        lda #1
        sta hs_wactive
        lda #HS_CREDITS
        sta txbuf+4
        lda #HS_CHUNK
        sta txbuf+5
        lda #HS_GUARD
        sta txbuf+6
        lda #4
        sta tlen
        lda #ST_OK
        jmp reply

; WACK: report and clear the CRC-good data frames since the last WACK.
; Reply: ngood, bad frames, range refusals, then ngood offsets (lo, hi).
; A lost reply is replayed from the cache by a same-SEQ retry.
hs_wack:
        lda rxbuf+2
        cmp #1
        beq :+
        jmp @badlen
:       lda hs_wactive
        bne :+
        jmp @off
:
        lda hs_ngood
        sta txbuf+4
        lda hs_wbad
        sta txbuf+5
        lda hs_wbound
        sta txbuf+6
        ldx #0
        ldy #0
@c:     cpx hs_ngood
        beq @done
        lda hs_goodlo,x
        sta txbuf+7,y
        lda hs_goodhi,x
        sta txbuf+8,y
        iny
        iny
        inx
        bne @c
@done:  tya
        clc
        adc #4
        sta tlen
        lda hs_ngood            ; totals
        clc
        adc hs_wgood
        sta hs_wgood
        bcc :+
        inc hs_wgood+1
:       lda hs_wbad
        clc
        adc hs_wbadt
        sta hs_wbadt
        bcc :+
        inc hs_wbadt+1
:       lda hs_wrx              ; A2TOP RX bytes, added per burst
        sta cnt
        topadd top_rx
        lda hs_wrx+1
        beq @clr
        clc
        adc top_rx+1
        sta top_rx+1
        bcc @clr
        topinc top_rx+2, 2
@clr:   lda #0
        sta hs_ngood
        sta hs_wbad
        sta hs_wbound
        sta hs_wrx
        sta hs_wrx+1
        lda #ST_OK
        jmp reply
@off:   lda #ST_UNAVAIL
        jmp reply
@badlen:
        lda #ST_BADLEN
        jmp reply

; WEND: close the stream. Reply: good frames (16), bad frames (16).
hs_wend:
        lda rxbuf+2
        cmp #1
        bne @badlen
        lda #0
        sta hs_wactive
        lda hs_wgood
        sta txbuf+4
        lda hs_wgood+1
        sta txbuf+5
        lda hs_wbadt
        sta txbuf+6
        lda hs_wbadt+1
        sta txbuf+7
        lda #5
        sta tlen
        lda #ST_OK
        jmp reply
@badlen:
        lda #ST_BADLEN
        jmp reply

; VERIFY addr(2) len(2) flags(1): CRC-16/CCITT-FALSE of the range, ~30
; cycles per byte (16 KiB in ~0.5 s), for byte-exact final checks
; without reading the data back.
hs_verify:
        jsr hs_range
        bcc :+
        jmp reply
:       jsr hs_crcmem
        lda crc
        sta txbuf+4
        lda crc+1
        sta txbuf+5
        lda #3
        sta tlen
        lda #ST_OK
        jmp reply

; crc = CRC-16 of hs_left bytes at (ptr): 32 cycles per byte (whole
; pages, then the remainder; the 16-bit count is not touched per byte).
hs_crcmem:
        lda #$FF
        sta crc
        sta crc+1
        ldy #0
        lda hs_left+1           ; whole pages
        sta hs_n
        beq @tail
@l:     lda (ptr),y             ; 5
        eor crc+1               ; 3
        tax                     ; 2
        lda crc                 ; 3
        eor hs_crchi,x          ; 4
        sta crc+1               ; 3
        lda hs_crclo,x          ; 4
        sta crc                 ; 3
        iny                     ; 2
        bne @l                  ; 3   [32]
        inc ptr+1
        dec hs_n
        bne @l
@tail:  ldy #0
        cpy hs_left
        beq @done
@t:     lda (ptr),y
        eor crc+1
        tax
        lda crc
        eor hs_crchi,x
        sta crc+1
        lda hs_crclo,x
        sta crc
        iny
        cpy hs_left
        bne @t
@done:  rts

; DECOMP src(2) slen(2) dst(2) dlen(2): decode a ZX02 stream from
; [src, src+slen) into [dst, dst+dlen) with the bounded decoder, then
; reply status, output length (16) and the output's CRC-16. The output is
; validated in WHOLE PAGES ($0200-$BFFF, clear of the monitor, not
; overlapping the input), because the decoder bounds writes by page; the
; input must lie in $0200-$BFFF. A malformed stream ends with status 1
; plus the decoder's reason (1 output, 2 input, 3 back-reference) and
; can only have written inside the validated output pages.
; Bounded ZX02 decoder: zero page aliases are monitor locations that are
; idle while a command executes (transmit pointer, range temporaries).
zb_offhi = cnt
zb_bitr  = tmp
zb_src   = hs_src
zb_dst   = ptr
zb_pntr  = endlo                ; endlo, endhi are adjacent

.ifndef TCP_STREAM
HS_DECOMP = 7
hs_decomp:
        lda hs_active           ; staged by streamed WRITE: same engine rule
        bne :+
        lda #ST_UNAVAIL
        jmp reply
:       jsr hs_dvalid           ; C set: refused, A = status
        bcc @go
        jmp reply
@go:    lda hs_dargs
        sta zb_src
        lda hs_dargs+1
        sta zb_src+1
        lda hs_dargs+4
        sta zb_dst
        sta zb_base
        lda hs_dargs+5
        sta zb_dst+1
        sta zb_base+1
        jsr zx02b_decode
        bcc @ok
        sta txbuf+4             ; reason
        lda #1
        sta txbuf+5
        lda #3
        sta tlen
        lda #ST_BADLEN
        jmp reply
@ok:    lda zb_dst              ; output length = end - dst
        sec
        sbc hs_dargs+4
        sta hs_left
        sta txbuf+4
        lda zb_dst+1
        sbc hs_dargs+5
        sta hs_left+1
        sta txbuf+5
        lda hs_dargs+4          ; CRC of the output (block checksum)
        sta ptr
        lda hs_dargs+5
        sta ptr+1
        jsr hs_crcmem
        lda crc
        sta txbuf+6
        lda crc+1
        sta txbuf+7
        lda #5
        sta tlen
        lda #ST_OK
        jmp reply

; DECOMP argument checks; sets zb_dlim and zb_slim. C clear = accepted.
hs_dvalid:
        lda rxbuf+2
        cmp #9                  ; subcommand + four 16-bit arguments
        beq :+
        lda #ST_BADLEN
        sec
        rts
:       ldx #7                  ; copy the 8 argument bytes
@cp:    lda rxbuf+4,x
        sta hs_dargs,x
        dex
        bpl @cp
        lda hs_dargs+2          ; slen >= 1, dlen >= 1
        ora hs_dargs+3
        beq @badlen
        lda hs_dargs+6
        ora hs_dargs+7
        beq @badlen
        ; output pages: first = dst_hi, limit = ceil((dst + dlen) / 256)
        lda hs_dargs+4
        clc
        adc hs_dargs+6
        tax
        lda hs_dargs+5
        adc hs_dargs+7
        bcs @badlen             ; past $FFFF
        cpx #1                  ; round up a partial last page
        adc #0
        sta zb_dlim
        cmp #$C1                ; last output page must be <= $BF
        bcs @io
        lda hs_dargs+5
        cmp #2
        bcc @self               ; zero page or stack
        ; monitor pages [>start, >(mon_end-1)] must not meet the output
        cmp #>(mon_end-1)+1
        bcs @in                 ; first page above the monitor: ok
        lda zb_dlim
        cmp #>start+1
        bcs @self               ; reaches the monitor's first page
@in:    ; input [src, src+slen): $0200-$BFFF, and outside the output pages
        lda hs_dargs
        clc
        adc hs_dargs+2
        tax
        lda hs_dargs+1
        adc hs_dargs+3
        bcs @badlen
        cpx #1
        adc #0
        sta zb_slim             ; first page past the input
        cmp #$C1
        bcs @io
        lda hs_dargs+1
        cmp #2
        bcc @self
        cmp zb_dlim             ; input starts at or above the output end
        bcs @ok
        lda zb_slim             ; or ends at or below the output start
        cmp hs_dargs+5
        beq @ok
        bcc @ok
@self:  lda #ST_SELF
        sec
        rts
@io:    lda #ST_IOPROT
        sec
        rts
@badlen:
        lda #ST_BADLEN
        sec
        rts
@ok:    clc
        rts

        .include "../zcodec/zx02b.s"
.endif

        .segment "RODATA"
hs_115200: .byte "115200", " 9600 "

; CRC-16/CCITT-FALSE byte table, computed by the assembler:
; T[i] = 8 shift/xor steps of (i << 8), poly $1021. Page aligned (HSTAB in
; diskless.cfg) so indexed loads never take the page-crossing cycle.
        .segment "HSTAB"
hs_crchi:
.repeat 256, I
        .scope
        c .set I << 8
        .repeat 8
        c .set ((c << 1) .bitxor (((c & $8000) <> 0) * $1021)) & $FFFF
        .endrepeat
        .byte >c
        .endscope
.endrepeat
hs_crclo:
.repeat 256, I
        .scope
        c .set I << 8
        .repeat 8
        c .set ((c << 1) .bitxor (((c & $8000) <> 0) * $1021)) & $FFFF
        .endrepeat
        .byte <c
        .endscope
.endrepeat

        .segment "DATA"
hs_active:  .res 1              ; nonzero: serve and txframe use this engine
hs_flags:   .res 1              ; HS_ENGINE | HS_RTSGATE from prepare v2
rate_target: .res 1             ; control value for rate_start
hs_end:     .res 1
hs_body:    .res 1
hs_esc:     .res 1
hs_txb:     .res 1
hs_wd:      .res 1              ; idle watchdog, slow ticks
hs_wdlo:    .res 1              ; fast ticks per slow tick
hs_pend:    .res 1              ; pending-confirm budget, slow ticks
hs_txwd:    .res 2              ; transmit stall bound, fast units
hs_left:    .res 2
hs_off:     .res 2
hs_n:       .res 1
hs_nframes: .res 2
hs_nerr:    .res 2
hs_isdata:  .res 1              ; current frame is a WRITE data frame
hs_wactive: .res 1              ; streamed WRITE accepting data frames
hs_wb6:     .res 2              ; destination base - 6
hs_wlen:    .res 2              ; destination length
hs_lim:     .res 1              ; high byte of wlen - 247 (0: always exact)
hs_ngood:   .res 1              ; CRC-good data frames since the last WACK
hs_goodlo:  .res HS_CREDITS     ; their offsets
hs_goodhi:  .res HS_CREDITS
hs_wbad:    .res 1              ; CRC-bad data frames since the last WACK
hs_wbound:  .res 1              ; data frames refused by the range check
hs_wrx:     .res 2              ; data frame bytes since the last WACK
hs_wgood:   .res 2              ; good frames since WBEGIN
hs_wbadt:   .res 2              ; bad frames since WBEGIN
hs_novrh:   .res 2
hs_hsum:    .res 1              ; data-frame header sum (LEN + offset + $5A)
.ifndef TCP_STREAM
hs_dargs:   .res 8              ; DECOMP src, slen, dst, dlen
zb_dlim:    .res 1              ; bounded ZX02: first output page past the end
zb_slim:    .res 1              ;   first input page past the end
zb_base:    .res 2              ;   output start
zb_t:       .res 2              ;   scratch
zb_atlim:   .res 1              ;   output reached its limit page              ; benign overruns between frames (flag lost to a flag)
.endif
