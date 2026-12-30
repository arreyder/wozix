; A2MON v1 -- management monitor for the Apple IIe over a Super Serial Card.
; Protocol: docs/architecture/serial-protocol.md (section "v1 as built").
;
; Three builds from this source:
;   foreground (default): A2MON.SYSTEM at $2000, owns the machine, polls the
;     6551 directly (the SSC firmware is never used).
;   diskless (-D DISKLESS): NMOS foreground monitor at $6000, called
;     from Applesoft, with bounded UART waits and return to the caller.
;   resident (-D RESIDENT): A2MONR, BRUN from BASIC.SYSTEM. A loader at $4000
;     reserves pages below HIMEM with GETBUFR, relocates the monitor to that
;     page (table from cmd/a2reloc, see res.cfg), copies it there,
;     registers a ProDOS interrupt handler (MLI ALLOC_INTERRUPT) and returns.
;     The 6551 receive IRQ then feeds bytes to the monitor while BASIC or a
;     BRUN program keeps running. The handler SWAPS zero page $06-$1F with
;     its own saved image on entry and exit, so the interrupted program's
;     zero page is untouched and the monitor's state persists.
;
; Frame:  $7E, then escaped body: SEQ CMD LEN PAYLOAD[LEN] CRCLO CRCHI
;         escape: $7E -> $7D $5E, $7D -> $7D $5D. A raw $7E always restarts.
;         CRC-16/CCITT-FALSE (poly $1021, init $FFFF) over SEQ..PAYLOAD.
; Reply:  same SEQ, CMD|$80, payload starts with a status byte.
; Retry:  a request whose SEQ equals the last executed one is answered
;         from the cached reply without re-executing (POKE/CALL idempotent).
; Bad CRC or overlong frames are counted and dropped (host times out, retries).

.ifdef DISKLESS
        .setcpu "6502"
.else
        .setcpu "65SC02"   ; base CMOS only
.endif

.ifdef STREAMCRC
.if (.not .defined(DISKLESS)) .or (.not .defined(DASHBOARD))
        .error "STREAMCRC requires the diskless dashboard build"
.endif
.endif
.ifdef HIGHSPEED
.if (.not .defined(STREAMCRC)) .or (.not .defined(BAUD_SWITCH))
        .error "HIGHSPEED requires the streaming, baud-capable dashboard build"
.endif
.endif

; Preserve the CMOS encodings in the existing builds.
.macro branch target
.ifdef DISKLESS
        jmp target
.else
        bra target
.endif
.endmacro

.macro clear dest
.ifdef DISKLESS
        lda #0
        sta dest
.else
        stz dest
.endif
.endmacro

.macro addone
.ifdef DISKLESS
        clc
        adc #1
.else
        inc a
.endif
.endmacro

.ifndef SLOT
SLOT = 2
.endif
        .assert SLOT >= 1 .and SLOT <= 7, error, "SSC slot must be 1-7"
.ifndef RATE
RATE = $1E                      ; 1 stop, 8 data, internal clock, 9600 baud
.endif

ACIA_DATA = $C088 + SLOT * 16
ACIA_STAT = $C089 + SLOT * 16
ACIA_CMD  = $C08A + SLOT * 16
ACIA_CTRL = $C08B + SLOT * 16

.ifdef DASHBOARD
        .export ready, crcinit, crcbyte, crcbuf_rx, frame, feed, txframe, putraw
        .export top_init, top_tick, top_hex, top_nybble, top_on, top_off, top_command
.macro topinc counter, bytes
        .repeat bytes, i
        inc counter+i
        .if i < bytes-1
        bne :+
        .endif
        .endrepeat
:
.endmacro

.macro topadd counter
        lda cnt
        clc
        adc counter
        sta counter
        bcc :+
        topinc counter+1, 3
.endmacro

.endif

.ifdef NATIVE_IPV4
HELLO_IPV4 = $20
.else
HELLO_IPV4 = 0
.endif
.ifdef HIGHSPEED
HELLO_HS = $40
.else
HELLO_HS = 0
.endif
MAXLEN  = 250                   ; max payload either direction
PROTO   = 1
.ifdef RESIDENT
        .export irq, nirq, nrx, nbad, zpsave   ; debug symbols in the .lbl file
.endif

ST_OK     = 0
ST_BADLEN = 1
ST_IOPROT = 2                   ; range touches $C000-$CFFF without flag
ST_SELF   = 3                   ; write would hit the monitor itself
ST_BADCMD = 4
ST_FAULT  = 5                   ; CALLed code hit BRK; payload = fault record
ST_UNAVAIL = 6                  ; command not available in this build (or state)
BRKV      = $03F0               ; ROM BREAK jumps through here (regs saved)
MON_PCL   = $3A                 ; ...where the Monitor's BREAK routine left them
MON_A     = $45                 ; A5H, XREG, YREG, STATUS, SPNT follow

HOME    = $FC58
PRBYTE  = $FDDA
CROUT   = $FD8E
COUT    = $FDED
MBOX    = $0300
MLI     = $BF00
GETBUFR = $BEF5                 ; BASIC.SYSTEM: A = pages -> A = buffer page

ZPBASE  = $06                   ; monitor zero page: $06-$1F (see linker cfg)
ZPLEN   = $1A

        .zeropage
crc:    .res 2
ptr:    .res 2
.ifdef NATIVE_IPV4
ip_ptr = ptr
.endif
cnt:    .res 1
tmp:    .res 1
lastseq: .res 1
havelast: .res 1
tlen:   .res 1                  ; reply payload length
jmpvec: .res 2
regp:   .res 1
endlo:  .res 1
endhi:  .res 1
.ifdef DISKLESS
waitlo: .res 1
waitmid: .res 1
waithi: .res 1
waitmask: .res 1
waitstat: .res 1
.ifdef DASHBOARD
top_ptr: .res 2
top_backup: .res 2
.endif
.ifdef HIGHSPEED
hs_src: .res 2                  ; hs.inc transmit source pointer
hs_tick: .res 1                 ; hs.inc poll divider
.ifdef NATIVE_IPV4
; Frame reception, packet dispatch, and transmission are synchronous.
; The high-speed transmitter reinitializes both fields after dispatch.
ip_sumlo = hs_src
ip_sumhi = hs_src+1
ip_limit = hs_tick
.endif
.endif
.endif

.ifdef RESIDENT
; ------------------------------------------------------------- loader ($4000)
        .segment "LOADER"
RES_PAGES = (__RES_SIZE__ + __RESBSS_SIZE__ + 255) / 256
        .import __RES_LOAD__, __RES_RUN__, __RES_SIZE__, __RESBSS_SIZE__

install:
        lda #<RES_PAGES
        jsr GETBUFR
        bcc @gotbuf
        jmp @nobuf
@gotbuf:
        sta got                 ; page GETBUFR handed out
        sec                     ; delta = got - link page (8-bit wrap)
        sbc #>__RES_RUN__
        sta delta
        beq @copy
        ; relocate: add delta to every high byte the table lists, in this
        ; file as loaded at $4000 (loader references to RES and the RES
        ; image itself). The loop below references no RES symbols.
        lda #<reloc_tab
        sta crc
        lda #>reloc_tab
        sta crc+1
        lda #<RELOC_COUNT
        sta rcnt
        lda #>RELOC_COUNT
        sta rcnt+1
@rl:    lda rcnt
        ora rcnt+1
        beq @copy
        ldy #0
        lda (crc),y             ; file offset -> address $4000 + offset
        sta ptr
        iny
        lda (crc),y
        clc
        adc #$40
        sta ptr+1
        ldy #0
        lda (ptr),y
        clc
        adc delta
        sta (ptr),y
        lda crc
        clc
        adc #2
        sta crc
        bcc :+
        inc crc+1
:       lda rcnt
        bne :+
        dec rcnt+1
:       dec rcnt
        bra @rl
@copy:  ldx #0                  ; copy RES_PAGES pages load -> run
        lda #<__RES_LOAD__
        sta ptr
        lda #>__RES_LOAD__
        sta ptr+1
        lda #<__RES_RUN__       ; dest pointer in crc: the loader runs under
        sta crc                 ; Applesoft, so it touches only $06-$09
        lda #>__RES_RUN__       ; (relocated above, like everything in RES)
        sta crc+1
        ldy #0
@cp:    lda (ptr),y
        sta (crc),y
        iny
        bne @cp
        inc ptr+1
        inc crc+1
        inx
        cpx #<RES_PAGES
        bne @cp
        ; One-time setup, run here in the loader (still at $4000) so it
        ; costs no resident memory; every RES address below is relocated.
        lda $FBB3               ; ROM is mapped here (called from BASIC);
        sta mid1                ; inside the IRQ, ProDOS has LC RAM mapped
        lda $FBC0
        sta mid2
        stz rstate
        stz incall
        stz parked
        stz nfault
        jsr zpswap              ; ZP <- monitor image (junk at first)
        stz havelast
        stz nrx
        stz nrx+1
        stz nbad
        stz nbad+1
        jsr zpswap              ; back to the caller's ZP
        lda BRKV                ; BRK anywhere now parks (reshook)
        sta oldbrk
        lda BRKV+1
        sta oldbrk+1
        lda #<reshook
        sta BRKV
        lda #>reshook
        sta BRKV+1
        jsr MLI
        .byte $40               ; ALLOC_INTERRUPT
        .addr @allocp
        bcs @fail
        lda #$09                ; DTR on, RX IRQ on, TX IRQ off, no parity
        sta ACIA_CMD
        lda #RATE
        sta ACIA_CTRL
        lda ACIA_DATA           ; drop any stale byte
        ldx #banner - msgs
        jmp @pr
@fail:  lda oldbrk              ; no interrupt slot: leave BRK as it was
        sta BRKV
        lda oldbrk+1
        sta BRKV+1
        rts
@allocp: .byte 2, 0
        .addr irq
@nobuf: ldx #msg_nobuf - msgs
        jsr @pr
        rts
@pr:    lda msgs,x
        beq @e2
        ora #$80
        jsr COUT
        inx
        bra @pr
@e2:    rts
got:    .byte 0
delta:  .byte 0
rcnt:   .word 0
msgs:
msg_nobuf: .byte "A2MONR: GETBUFR FAILED", $0D, 0
; printed by the loader during install
banner: .byte "A2MONR 1 RESIDENT (SSC SLOT ", '0'+SLOT, ", IRQ)", $0D, 0

        .segment "RELOC"
        .include "a2monr-reloc.inc"     ; build/bin/firmware (cmd/a2reloc)

; ------------------------------------------------------------- resident
        .segment "RES"
start:
; ProDOS interrupt handler: C clear = serviced, C set = not ours.
irq:    cld
        lda $C011               ; LC mapping as ProDOS dispatched us: a BRK
        sta irqlc               ; in CALLed code goes through the ROM, which
        lda $C012               ; maps ROM over $D000-$FFFF; callfault puts
        sta irqlc+1             ; this back before returning into ProDOS
        inc nirq                ; diagnostics: every handler entry
        bne :+
        inc nirq+1
:       lda ACIA_STAT           ; reading clears the 6551 IRQ flag
        bmi @ours
        sec
        rts
@ours:  and #$08                ; RDRF
        beq @done
        lda ACIA_DATA           ; per-byte path touches no zero page and
        jsr feed                ; must stay well under one byte time
        bcc @done               ; (~1040 cycles at 9600 baud)
        jsr zpswap              ; complete frame: monitor ZP in,
        jsr frame               ; verify + execute + reply,
        jsr zpswap              ; caller's ZP back
@done:  clc
        rts

; BRK anywhere while A2MONR is installed. The ROM's BREAK routine saved PC
; ($3A/$3B) and A X Y P S ($45-$49) and jumped through BRKV with I set.
; - inside a monitor CALL (IRQ context): unwind and reply FAULT, as the
;   foreground build does (callfault);
; - anywhere else: record the fault and PARK with interrupts on, so the
;   host can still PEEK/POKE/STATUS, read the record (FAULT) and choose how
;   to recover (RESUME). A key pressed at the machine instead runs the old
;   BRKV handler (the Monitor), the stock behaviour.
reshook:
        cld
        ldy #0                  ; frec+7: soft switches as the BRK left them,
@sw:    lda $C011,y             ; bit 7..0 = LCBNK2 LCRAM RAMRD RAMWRT
        asl a                   ;   INTCXROM ALTZP SLOTC3ROM 80STORE
        rol frec+7              ; (INTCXROM: the ROM's IRQ path sets it).
        iny                     ; abs,y within one page: no extra bus read
        cpy #8
        bne @sw
        sta $C006               ; SETSLOTCXROM
        lda incall
        beq @rec
        jmp callfault
@rec:   inc nfault
        lda MON_PCL             ; frec+0/1 = PC as BREAK saved it
        sta frec
        lda MON_PCL+1
        sta frec+1
        ldx #4                  ; frec+2..6 = A X Y P S ($45-$49)
@cp:    lda MON_A,x
        sta frec+2,x
        dex
        bpl @cp
        ldx MON_A+4             ; frec+8..15: the 8 bytes above S
        ldy #0
@st:    lda $0101,x
        sta frec+8,y
        inx
        iny
        cpy #8
        bne @st
        stz resume
        lda #1
        sta parked
        cli
@wait:  lda $C000               ; a key: hand over to the old handler
        bmi @key
        lda resume
        beq @wait
        sei
        stz parked
        ldx #$FF                ; a fresh stack, main memory, ROM, slot ROMs
        txs
        sta $C000               ; 80STOREOFF
        sta $C002               ; RAMRDOFF
        sta $C004               ; RAMWRTOFF
        sta $C008               ; ALTZPOFF
        sta $C006               ; SETSLOTCXROM
        sta $C00A               ; SETINTC3ROM (80-col firmware)
        lda $C082               ; ROM read, no LC write
        lda resume
        cmp #1
        bne @jmp
        cli                     ; BASIC runs with IRQs on: the monitor stays
        jmp $03D0               ; live after a BASIC.SYSTEM warm start
@jmp:   lda #$0B                ; jump (e.g. a boot ROM): the new code owns
        sta ACIA_CMD            ; the machine; 6551 RX IRQ off, I left set
        jmp (rsaddr)
@key:   sei
        stz parked
        jmp (oldbrk)

; zpswap: exchange $06-$1F with zpsave (entry and exit both call it).
zpswap: ldx #ZPLEN-1
@l:     lda ZPBASE,x
        tay
        lda zpsave,x
        sta ZPBASE,x
        tya
        sta zpsave,x
        dex
        bpl @l
        rts

.else
; ------------------------------------------------------------- foreground
        .segment "CODE"
.ifdef DISKLESS
; Applesoft CALL owns the caller's stack. Keep one saved stack position so
; a stalled receive or transmit can return even from inside a frame reply.
; BASIC's I/O vectors and slot-selection switches are never changed here.
.ifndef IDLE_BLOCKS
.ifdef DASHBOARD
IDLE_BLOCKS = 44                ; 44 * 256 * 128 * ~20 cycles at 1.02 MHz
.else
IDLE_BLOCKS = 22                ; 22 * 256 * 256 * ~20 cycles at 1.02 MHz
.endif
.endif
.ifdef DASHBOARD
WAIT_INNER = 128                ; sample a short VBL pulse at ~2.5 ms
TX_BLOCKS = 4
.else
WAIT_INNER = 0
TX_BLOCKS = 2                   ; bounded wait if the peer holds CTS
.endif

start:  php
        sei
        cld
        tsx
        stx entrysp
        ldx #ZPLEN-1
@save:  lda ZPBASE,x
        sta zpsave,x
        dex
        bpl @save
        lda ACIA_CMD
        sta oldcmd
        lda ACIA_CTRL
        sta oldctrl
        lda #$0B                ; 8N1, no UART echo or IRQs
        sta ACIA_CMD
        lda #RATE
        sta ACIA_CTRL
        lda ACIA_DATA           ; discard a stale byte from before CALL
        clear havelast
        clear rstate
        clear nrx
        clear nrx+1
        clear nbad
        clear nbad+1
        clear exiting
.ifdef DASHBOARD
        jsr top_init
.endif
.ifdef NATIVE_TCP
        jsr tcp_init
        clear packet_phase
.endif
.ifdef BAUD_SWITCH
        jsr rate_init
.endif
.ifdef HIGHSPEED
        jsr hs_init
.endif
serve:
.ifdef HIGHSPEED
        lda hs_active
        beq :+
        jmp hs_serve            ; byte-time engine (hs.inc)
:
.endif
        lda #$08
        sta waitmask
        lda #IDLE_BLOCKS
        jsr ready
.ifdef DASHBOARD
        topinc top_rx, 4
.endif
        lda ACIA_DATA
        ldx waitstat
        pha
        txa
        and #$07                ; overrun, framing or parity error
        beq @good
.ifdef DASHBOARD
        topinc top_uart, 2
        txa
        and #$04
        beq :+
        topinc top_overrun, 2
.endif
        pla
        clear rstate
        inc nbad
        bne serve
        inc nbad+1
        jmp serve
@good:  pla
        jsr feed
        bcc serve
        jsr frame
served:
.ifdef BAUD_SWITCH
        lda rate_change
        beq :+
        jsr rate_start
:
.endif
        lda exiting
        beq serve

; TDRE means the holding register drained. Allow one additional character
; time for the shift register before returning to firmware.
        lda #$10
        sta waitmask
        lda #TX_BLOCKS
        jsr ready
        ldx #0
@drain: dex
        nop
        bne @drain
.ifdef BAUD_SWITCH
        lda rate_state
        beq leave
        ldy #164               ; ~206 ms to deliver EXIT ACK at 19200
        jsr rate_guard
.endif
leave:
.ifdef DASHBOARD
        jsr top_off
.endif
        lda oldctrl
        sta ACIA_CTRL
        lda oldcmd
        sta ACIA_CMD
        ldx #ZPLEN-1
@load:  lda zpsave,x
        sta ZPBASE,x
        dex
        bpl @load
        ldx entrysp
        txs
        plp
        rts

; Return with the requested 6551 status bit set. Preserves X/Y. A local
; Escape or a finite UART stall unwinds to Applesoft via leave.
ready:
.ifdef BAUD_SWITCH
        pha
        lda rate_state
        cmp #1
        bne :+
        lda waitmask
        cmp #8
        bne :+
        pla
        jmp rate_rx
:       pla
.endif
        sta waithi
.ifdef DASHBOARD
        lda #WAIT_INNER
        sta waitlo
.else
        clear waitlo
.endif
        clear waitmid
@poll:  lda ACIA_STAT
        sta waitstat
        and waitmask
        bne @ready
        dec waitlo
        bne @poll
.ifdef DASHBOARD
        lda #WAIT_INNER
        sta waitlo
.endif
        lda $C000
        cmp #$9B
        bne @tick
        bit $C010
        jmp leave
@tick:
.ifdef DASHBOARD
        lda waitmask
        cmp #$08
        bne :+
        lda rstate
        bne :+
        txa
        pha
        tya
        pha
        jsr top_tick
        pla
        tay
        pla
        tax
:
.endif
        dec waitmid
        bne @poll
        dec waithi
        bne @poll
        jmp leave
@ready: rts

cmd_exit:
        lda rxbuf+2
        beq @ok
        lda #ST_BADLEN
        jmp reply
@ok:    lda #1
        sta exiting
        lda #ST_OK
        jmp reply
.else
start:  sei                     ; polled design: keep IRQs off
        cld
        lda #<brkhook           ; BRK in CALLed code reports a fault
        sta BRKV
        lda #>brkhook
        sta BRKV+1
        lda #$0B                ; no parity, no echo, IRQs off, DTR on
        sta ACIA_CMD
        lda #RATE
        sta ACIA_CTRL
        stz havelast
        stz rstate
        stz nrx
        stz nrx+1
        stz nbad
        stz nbad+1
        jsr HOME
        ldx #0
@b:     lda banner,x
        beq @bd
        ora #$80
        jsr COUT
        inx
        bra @b
@bd:    ldx #0                  ; mailbox: A2LB / done / tool asm / "A2MON"
@m:     lda mbdata,x
        sta MBOX,x
        inx
        cpx #mbdata_len
        bne @m
serve:  jsr getb
        jsr feed
        bcc serve
        jsr frame
        bra serve

getb:   lda ACIA_STAT
        and #$08                ; RDRF
        beq getb
        lda ACIA_DATA
        rts

; BRK inside CALLed code: the ROM's BREAK routine saved PC ($3A/$3B) and
; A X Y P S ($45-$49) and jumped through BRKV. Unwind to the CALL and reply
; FAULT: status, PC lo, PC hi, A, X, Y, P, S.
brkhook:
        cld
        sta $C006               ; SETSLOTCXROM (the ROM IRQ path set INTCXROM)
        jmp callfault

; MLI call(1) parmlist[1..MLIMAX]: copy the parameter list, run the call,
; reply status, MLI error (0 = ok), parmlist as the MLI left it. Pointers
; inside the list address the target's memory: POKE buffers first.
MLIMAX = 64
cmd_mli:
        lda rxbuf+2
        sec
        sbc #1
        beq @bad
        cmp #MLIMAX+1
        bcs @bad
        sta cnt
        lda rxbuf+3
        sta @call
        ldx #0
@c:     lda rxbuf+4,x
        sta mliparm,x
        inx
        cpx cnt
        bne @c
        jsr MLI
@call:  .byte 0                 ; patched above
        .word mliparm
        sta txbuf+4             ; A = error code (0 on success)
        cld
        sei
        ldx #0
@o:     lda mliparm,x
        sta txbuf+5,x
        inx
        cpx cnt
        bne @o
        inx                     ; + error byte + status byte
        inx
        stx tlen
        lda #ST_OK
        jmp reply
@bad:   lda #ST_BADLEN
        jmp reply

; BOOT slot(1-7): reply first (handle sends it), then jump to $Cn00 with
; ROM/slot ROMs mapped. The monitor is gone afterwards.
cmd_boot:
        lda rxbuf+2
        cmp #1
        bne @bad
        lda rxbuf+3
        beq @bad
        cmp #8
        bcs @bad
        ora #$C0
        sta bootpage
        lda #ST_OK
        jmp reply
@bad:   lda #ST_BADLEN
        jmp reply

; after the BOOT reply is on the wire
doboot: ldx #0                  ; let the last byte leave the 6551
@w:     dex
        bne @w
        lda $C082               ; ROM read, no LC write
        sta $C006               ; slot ROMs
        sta $C00A               ; internal $C3 ROM (80-col firmware)
        lda #0
        sta jmpvec
        lda bootpage
        sta jmpvec+1
        jmp (jmpvec)
.endif ; DISKLESS
.endif ; RESIDENT

; ---------------------------------------------------------------- handle
; A complete, CRC-valid request is in rxbuf: execute (or replay) and reply.
handle: inc nrx
        bne :+
        inc nrx+1
:       lda havelast
        beq @new
        lda rxbuf
        cmp lastseq
        bne @new
.ifdef DISKLESS
        ; A new host may reuse the previous host's sequence number.
        lda crc
        cmp reqcrc
        bne @new
        lda crc+1
        cmp reqcrc+1
        bne @new
.endif
.ifdef DASHBOARD
        topinc top_retry, 2
.endif
        jmp txframe             ; duplicate: replay cached reply
@new:
.ifdef DASHBOARD
        lda rxbuf+1
        cmp #2
        beq :+
        cmp #3
        beq :+
        cmp #4
        beq :+
        cmp #6
.ifdef NATIVE_IPV4
        beq :+
        cmp #$0F
.endif
        bne :++
:       sta top_cmd
:
.endif
        lda rxbuf
        sta lastseq
.ifdef DISKLESS
        lda crc
        sta reqcrc
        lda crc+1
        sta reqcrc+1
.endif
        lda #1
        sta havelast
.if (.not .defined(RESIDENT)) .and (.not .defined(DISKLESS))
        stz bootpage
        jsr dispatch
        jsr txframe
        lda bootpage
        beq @r
        jmp doboot
@r:     rts
.else
        jsr dispatch
.ifdef DASHBOARD
        lda top_cmd
        sta top_last
.endif
        jmp txframe
.endif

; ---------------------------------------------------------------- receive
; feed: one received byte in A. The resident build uses only absolute
; memory and X, so it can feed without swapping zero page. The optional
; diskless streaming build folds body bytes into CRC as they arrive.
; C set = complete frame in rxbuf, rlen bytes; C clear = nothing yet.
feed:   cmp #$7E
        bne @body
        clear ridx              ; a raw $7E always (re)starts a frame
        clear resc
.ifdef STREAMCRC
        jsr crcinit
.endif
        lda #1
        sta rstate
        clc
        rts
@body:  ldx rstate
        beq @no                 ; hunting: ignore
        cmp #$7D
        bne @plain
        sta resc
        clc
        rts
@plain: ldx resc
        beq @st
.ifdef DISKLESS
        ldx #0
        stx resc                ; keep A, the escaped byte
.else
        stz resc
.endif
        eor #$20
@st:    ldx ridx
        sta rxbuf,x
.ifdef STREAMCRC
        cpx #3
        bcc @hash               ; SEQ, CMD and LEN always belong to the CRC
        cpx bodyend
        bcs @advance            ; the two trailing checksum bytes
@hash:  jsr crcbyte             ; preserves X
@advance:
.endif
        inx
        stx ridx
        cpx #3
        bcc @no
.ifdef STREAMCRC
        bne @check
.endif
        lda rxbuf+2             ; LEN
        cmp #MAXLEN+1
        bcs @bad
.ifdef STREAMCRC
        adc #3                  ; C clear: SEQ CMD LEN, without checksum
        sta bodyend
        clc
        adc #2
.else
        adc #5                  ; C clear: SEQ CMD LEN + CRC(2)
.endif
        sta ftmp
.ifdef STREAMCRC
@check:
.endif
        cpx ftmp
        bcc @no
        clear rstate            ; frame complete
        stx rlen
        sec
        rts
@bad:   clear rstate
        inc nbad
        bne @no
        inc nbad+1
@no:    clc
        rts

; frame: verify the CRC of the frame feed completed, then execute/reply.
frame:
.ifndef STREAMCRC
        lda rlen
        sec
        sbc #2
        jsr crcbuf_rx
.endif
        ldx rlen
        lda crc
        cmp rxbuf-2,x
        bne @bad
        lda crc+1
        cmp rxbuf-1,x
        bne @bad
        jmp handle
@bad:
.ifdef DASHBOARD
        topinc top_crc, 2
.endif
        inc nbad
        bne :+
        inc nbad+1
:       rts

; crcbuf_rx: crc = CRC16(rxbuf[0..A-1])
crcbuf_rx:
        sta cnt
        jsr crcinit
        ldx #0
@l:     cpx cnt
        beq @d
        lda rxbuf,x
        jsr crcbyte
        inx
        branch @l
@d:     rts

crcinit:
        lda #$FF
        sta crc
        sta crc+1
        rts

; crcbyte: CRC-16/CCITT-FALSE update with A. Preserves X.
crcbyte:
        eor crc+1
        sta crc+1
        ldy #8
@l:     asl crc
        rol crc+1
        bcc @n
        lda crc+1
        eor #$10
        sta crc+1
        lda crc
        eor #$21
        sta crc
@n:     dey
        bne @l
        rts

; ---------------------------------------------------------------- transmit
; txframe: send txbuf as SEQ CMD LEN PAYLOAD (txbuf[2] = len) + CRC.
txframe:
.ifdef HIGHSPEED
        lda hs_active
        beq :+
        jmp hs_txframe
:
.endif
        lda #$7E
        jsr putraw
        lda txbuf+2
        clc
        adc #3
        sta cnt
        jsr crcinit
        ldx #0
@l:     lda txbuf,x
        jsr crcbyte
        lda txbuf,x
        jsr putesc
        inx
        cpx cnt
        bne @l
        lda crc
        jsr putesc
        lda crc+1
        jmp putesc

putesc: cmp #$7E
        beq @e
        cmp #$7D
        bne putraw
@e:     pha
        lda #$7D
        jsr putraw
        pla
        eor #$20
putraw: pha
.ifdef DISKLESS
        lda #$10
        sta waitmask
        lda #TX_BLOCKS
        jsr ready
.else
@w:     lda ACIA_STAT
        and #$10                ; TDRE
        beq @w
.endif
        pla
        sta ACIA_DATA
.ifdef DASHBOARD
        topinc top_tx, 4
.endif
        rts

; ---------------------------------------------------------------- dispatch
; Request payload starts at rxbuf+3; reply payload is built at txbuf+3.
dispatch:
        lda rxbuf
        sta txbuf
        lda rxbuf+1
        ora #$80
        sta txbuf+1
        lda #1
        sta tlen                ; status byte only, by default
.ifdef BAUD_SWITCH
        lda rate_state
        cmp #1
        bne @normal_rate
        lda rxbuf+1
        cmp #RATE_CMD
.ifdef NATIVE_TCP
        bne :+
        jmp cmd_rate
:
.else
        beq cmd_rate_j
.endif
        jmp rate_refuse
@normal_rate:
.endif
.ifdef NATIVE_IPV4
        lda rxbuf+1
        cmp #$0F
        bne :+
        jmp cmd_ipv4
:       cmp #$10
        bne :+
        jmp cmd_netstats
:
.ifdef NATIVE_TCP
        cmp #$18
        bne :+
        jmp cmd_tcppoll
:       cmp #$19
        bne :+
        jmp cmd_tcpstats
:
        cmp #$1A
        bne :+
        jmp cmd_packet_put
:       cmp #$1B
        bne :+
        jmp cmd_packet_get
:
.endif
.endif
        lda rxbuf+1
        cmp #1
        beq cmd_hello
        cmp #2
        beq cmd_peek_j
        cmp #3
        beq cmd_poke_j
        cmp #4
        beq cmd_call_j
        cmp #5
        beq cmd_status_j
        cmp #6
        beq cmd_echo_j
        cmp #7
        beq cmd_aux_j
        cmp #8
        beq cmd_mli_j
        cmp #9
        beq cmd_boot_j
        cmp #10
        beq cmd_fault_j
        cmp #11
        beq cmd_resume_j
.ifdef DISKLESS
        cmp #12
        beq cmd_exit_j
.ifdef DASHBOARD
        cmp #13
        beq cmd_top_j
.endif
.ifdef BAUD_SWITCH
        cmp #RATE_CMD
        beq cmd_rate_j
.endif
.ifdef HIGHSPEED
        cmp #HS_CMD
        bne :+
        jmp cmd_hs
:
.endif
.endif
        lda #ST_BADCMD
reply:  sta txbuf+3
        lda tlen
        sta txbuf+2
        rts
cmd_peek_j:   jmp cmd_peek
cmd_poke_j:   jmp cmd_poke
cmd_call_j:   jmp cmd_call
cmd_status_j: jmp cmd_status
cmd_echo_j:   jmp cmd_echo
.ifdef DISKLESS
cmd_exit_j:   jmp cmd_exit
.ifdef DASHBOARD
cmd_top_j:    jmp top_command
.endif
.ifdef BAUD_SWITCH
cmd_rate_j:   jmp cmd_rate
.endif
cmd_mli_j:
cmd_boot_j:
cmd_aux_j:
cmd_fault_j:
cmd_resume_j:
        lda #ST_UNAVAIL
        jmp reply
.elseif .defined(RESIDENT)
cmd_fault_j:  jmp cmd_fault
cmd_resume_j: jmp cmd_resume
cmd_mli_j:                      ; MLI from interrupt context is unsafe, and
cmd_boot_j:                     ; BOOT would pull the rug from the program;
cmd_aux_j:                      ; AUX would cost the resident a 7th page
        lda #ST_UNAVAIL
        jmp reply
.else
cmd_mli_j:    jmp cmd_mli
cmd_boot_j:   jmp cmd_boot
cmd_aux_j:    jmp cmd_aux
cmd_fault_j:                    ; resident only: the foreground build
cmd_resume_j:                   ; reports a CALL's BRK in the CALL reply
        lda #ST_UNAVAIL
        jmp reply
.endif

; HELLO -> status, proto, machine id ($FBB3, $FBC0), slot, load lo/hi,
;          end lo/hi, maxlen, flags (bit 0 = resident, bit 1 = diskless)
cmd_hello:
        lda #PROTO
        sta txbuf+4
.ifdef RESIDENT
        lda mid1                ; captured at install (loader)
        sta txbuf+5
        lda mid2
        sta txbuf+6
.else
        lda $FBB3
        sta txbuf+5
        lda $FBC0
        sta txbuf+6
.endif
        lda #SLOT
        sta txbuf+7
        lda #<start
        sta txbuf+8
        lda #>start
        sta txbuf+9
        lda #<mon_end
        sta txbuf+10
        lda #>mon_end
        sta txbuf+11
        lda #MAXLEN
        sta txbuf+12
.ifdef RESIDENT
        lda #1                  ; flags bit 0: resident (IRQ context; under
.elseif .defined(DISKLESS)
.ifdef DASHBOARD
.ifdef STREAMCRC
.ifdef BAUD_SWITCH
        lda #(30 | HELLO_IPV4 | HELLO_HS)
.else
        lda #14
.endif
.else
        lda #6
.endif
.else
        lda #2
.endif
.else                           ; ProDOS $D000-$FFFF reads see LC RAM, not ROM)
        lda #0
.endif
        sta txbuf+13
.ifdef NATIVE_TCP
        lda #3                  ; extension byte: native TCP and staged IPv4
        sta txbuf+14
        lda #12
.else
        lda #11
.endif
        sta tlen
        lda #ST_OK
        jmp reply

; range check helpers. In: ptr = start, A = length (>=1), rxbuf+5 = flags.
; Sets endlo/endhi = start+len-1. C set = refused (A = status).
chkrange:
        clc
        adc ptr
        sta endlo
        lda ptr+1
        adc #0
        sta endhi
        lda endlo               ; end = start + len - 1
        bne :+
        dec endhi
:       dec endlo
        lda endhi
        cmp ptr+1
        bcc @wrap               ; wrapped past $FFFF
        lda rxbuf+5
        and #1
        bne @ok                 ; allow_io
        ; overlap with $C000-$CFFF: start <= $CFFF && end >= $C000
        lda ptr+1
        cmp #$D0
        bcs @ok
        lda endhi
        cmp #$C0
        bcc @ok
        lda #ST_IOPROT
        sec
        rts
@wrap:  lda #ST_BADLEN
        sec
        rts
@ok:    clc
        rts

; PEEK addr(2) len(1) flags(1)
cmd_peek:
        lda rxbuf+2
        cmp #4
        bne @badlen
        lda rxbuf+3
        sta ptr
        lda rxbuf+4
        sta ptr+1
        lda rxbuf+5             ; len field sits before flags: re-map
        pha
        lda rxbuf+6             ; flags
        sta rxbuf+5
        pla
        beq @badlen
        cmp #MAXLEN
        bcs @badlen
        sta cnt
        jsr chkrange
        bcs @rep
        ldy #0
@c:     lda (ptr),y
        sta txbuf+4,y
        iny
        cpy cnt
        bne @c
.ifdef DASHBOARD
        topadd top_reads
.endif
        lda cnt
        addone
        sta tlen
        lda #ST_OK
@rep:   jmp reply
@badlen: lda #ST_BADLEN
        jmp reply

; POKE addr(2) flags(1) data[n]
cmd_poke:
        lda rxbuf+2
        sec
        sbc #3
        beq @badlen
        bcc @badlen
        sta cnt
        lda rxbuf+3
        sta ptr
        lda rxbuf+4
        sta ptr+1
        lda cnt
        jsr chkrange            ; flags already at rxbuf+5
        bcs @rep
        ; refuse overlap with the monitor image start..mon_end-1 and its ZP
        lda ptr+1               ; start <= mon_end-1 ?
        cmp #>mon_end
        bcc @s1
        bne @zp
        lda ptr
        cmp #<mon_end
        bcs @zp
@s1:    lda endhi               ; end >= start_of_monitor ?
        cmp #>start
        bcc @zp
        bne @self
        lda endlo
        cmp #<start
        bcs @self
@zp:
.ifdef DISKLESS
        ; Avoid overwriting the CPU stack and the saved Applesoft return
        ; address. Existing I/O protection and the monitor range still apply.
        lda ptr+1
        cmp #2
        bcs @go
        lda endhi
        bne @self
.endif
        lda ptr+1               ; zero page $06-$1F used by the monitor
        bne @go
        lda ptr
        cmp #$20
        bcs @go
        lda endhi
        bne @self
        lda endlo
        cmp #$06
        bcs @self
@go:    ldy #0
@c:     lda rxbuf+6,y
        sta (ptr),y
        iny
        cpy cnt
        bne @c
.ifdef DASHBOARD
        topadd top_writes
.endif
        lda #ST_OK
@rep:   jmp reply
@self:  lda #ST_SELF
        jmp reply
@badlen: lda #ST_BADLEN
        jmp reply

; CALL addr(2) A X Y P -> status A X Y P S
cmd_call:
        lda rxbuf+2
        cmp #6
        bne @badlen
        lda rxbuf+3
        sta jmpvec
        lda rxbuf+4
        sta jmpvec+1
.ifdef DASHBOARD
        sta top_call+1
        lda jmpvec
        sta top_call
        jsr top_calling
.endif
        lda rxbuf+8
        and #$F7                ; never enter with decimal mode set by mistake?
        ora #$04                ; keep I set (polled monitor)
        pha
.ifndef DISKLESS
        tsx                     ; S before the JSR: the BRK hook unwinds to
        inx                     ; here (+1: the P byte pushed above)
        stx callsp
.endif
.ifdef RESIDENT
        lda #1
        sta incall
.endif
        lda rxbuf+5
        ldx rxbuf+6
        ldy rxbuf+7
        plp
        jsr @go
        php
.ifdef RESIDENT
        stz incall
.endif
        sta txbuf+4
        stx txbuf+5
        sty txbuf+6
        pla
        sta txbuf+7
        tsx
        stx txbuf+8
        cld
        sei
.ifdef DASHBOARD
        jsr top_polling
.endif
        lda #6
        sta tlen
        lda #ST_OK
        jmp reply
@go:    jmp (jmpvec)
@badlen: lda #ST_BADLEN
        jmp reply

; STATUS -> status, frames ok (2), frames bad (2), S, last seq
cmd_status:
        lda nrx
        sta txbuf+4
        lda nrx+1
        sta txbuf+5
        lda nbad
        sta txbuf+6
        lda nbad+1
        sta txbuf+7
        tsx
        stx txbuf+8
        lda lastseq
        sta txbuf+9
        lda #7
        sta tlen
        lda #ST_OK
        jmp reply

.if (.not .defined(RESIDENT)) .and (.not .defined(DISKLESS))
; AUX op(1) bank(1) addr(2) len(1) [data[len]] -> status [data]
; RamWorks auxiliary memory: op 0 reads len bytes, op 1 writes data. The
; range must lie in $0200-$BFFF, which is what the IIe firmware's AUXMOVE
; ($C311) reaches; it copies from ROM, so the monitor never has RAMRD set
; under its own code. The bank register ($C073) is write-only: the monitor
; selects BANK and afterwards always selects bank 0 (ProDOS's /RAM bank).
; Monitor ZP $3C-$43 (AUXMOVE's A1/A2/A4) is saved and restored.
AUXMOVE = $C311
cmd_aux:
        bra @chk
@bad0:  jmp @bad
@chk:
        lda rxbuf+2
        cmp #5
        bcc @bad0
        lda rxbuf+7             ; len
        beq @bad0
        cmp #MAXLEN             ; read reply: status + len <= MAXLEN
        bcs @bad0
        sta cnt
        lda rxbuf+3             ; op
        beq @rdlen
        cmp #1
        bne @bad0
        lda rxbuf+2             ; write: payload = 5 + len
        sec
        sbc #5
        cmp cnt
        bne @bad0
        bra @range
@rdlen: lda rxbuf+2
        cmp #5
        bne @bad0
@range: lda rxbuf+6             ; start >= $0200
        cmp #2
        bcc @bad0
        lda rxbuf+5             ; end = start + len - 1 <= $BFFF
        clc
        adc cnt
        sta endlo
        lda rxbuf+6
        adc #0
        sta endhi
        lda endlo
        bne :+
        dec endhi
:       dec endlo
        lda endhi
        cmp #$C0
        bcs @bad0
        ldx #7
@sv:    lda $3C,x
        sta auxzp,x
        dex
        bpl @sv
        lda rxbuf+4
        sta $C073               ; RamWorks bank
        sta $C00A               ; internal $C3 ROM (AUXMOVE lives there)
        lda rxbuf+3
        bne @wr
        lda rxbuf+5             ; read: aux start..end -> txbuf+4
        sta $3C
        lda rxbuf+6
        sta $3D
        lda endlo
        sta $3E
        lda endhi
        sta $3F
        lda #<(txbuf+4)
        sta $42
        lda #>(txbuf+4)
        sta $43
        clc                     ; aux -> main
        jsr AUXMOVE
        lda cnt
        inc a
        sta tlen
        bra @done
@wr:    lda #<(rxbuf+8)         ; write: rxbuf+8.. -> aux start
        sta $3C
        lda #>(rxbuf+8)
        sta $3D
        lda #<(rxbuf+7)
        clc
        adc cnt
        sta $3E
        lda #>(rxbuf+7)
        adc #0
        sta $3F
        lda rxbuf+5
        sta $42
        lda rxbuf+6
        sta $43
        sec                     ; main -> aux
        jsr AUXMOVE
@done:  stz $C073               ; back to bank 0
        ldx #7
@rs:    lda auxzp,x
        sta $3C,x
        dex
        bpl @rs
        lda #ST_OK
        jmp reply
@bad:   lda #ST_BADLEN
        jmp reply
.endif

.ifndef DISKLESS
; A BRK inside CALLed code (both builds). The ROM's BREAK routine saved PC
; ($3A/$3B) and A X Y P S ($45-$49). Unwind to the CALL and reply FAULT:
; status, PC lo, PC hi, A, X, Y, P, S.
callfault:
        sei
        ldx callsp
        txs
.ifdef RESIDENT
        stz incall
        bit irqlc+1             ; LC RAM was mapped (RDLCRAM bit 7)?
        bpl @lcdone
        bit irqlc               ; bank 2 (RDLCBNK2 bit 7)?
        bpl @b1
        lda $C083               ; read RAM bank 2, write enabled
        lda $C083
        bra @lcdone
@b1:    lda $C08B               ; read RAM bank 1, write enabled
        lda $C08B
@lcdone:
.endif
        lda MON_PCL
        sta txbuf+4
        lda MON_PCL+1
        sta txbuf+5
        ldx #4
@r:     lda MON_A,x             ; $45-$49
        sta txbuf+6,x
        dex
        bpl @r
        lda #8                  ; status + PCL PCH A X Y P S
        sta tlen
        lda #ST_FAULT
        jmp reply
.endif

.ifdef RESIDENT
; FAULT -> status, faults (count, 8-bit), parked (0/1), record[16]:
; PC lo hi, A X Y P S, switches, 8 stack bytes above S (see reshook)
cmd_fault:
        lda nfault
        sta txbuf+4
        lda parked
        sta txbuf+5
        ldx #15
@c:     lda frec,x
        sta txbuf+6,x
        dex
        bpl @c
        lda #19
        sta tlen
        lda #ST_OK
        jmp reply

; RESUME mode(1) [addr lo hi] -> status. Only while parked after a fault:
; mode 1 = BASIC.SYSTEM warm start ($3D0); mode 2 = jump to addr (e.g. a
; slot's $Cn00 boot ROM). Both start on a fresh stack with main memory,
; ROM and slot ROMs mapped. The park loop acts once this reply is sent.
cmd_resume:
        lda parked
        beq @no
        lda rxbuf+3
        cmp #1
        beq @ok
        cmp #2
        bne @bad
        lda rxbuf+2
        cmp #3
        bne @bad
        lda rxbuf+4
        sta rsaddr
        lda rxbuf+5
        sta rsaddr+1
        lda #2
@ok:    sta resume
        lda #ST_OK
        jmp reply
@no:    lda #ST_UNAVAIL
        jmp reply
@bad:   lda #ST_BADLEN
        jmp reply
.endif

; ECHO payload -> status, payload
cmd_echo:
.ifdef DISKLESS
        lda rxbuf+2
        cmp #MAXLEN
        bcc :+
        lda #ST_BADLEN
        jmp reply
:
.endif
        ldx #0
@c:     cpx rxbuf+2
        beq @d
        lda rxbuf+3,x
        sta txbuf+4,x
        inx
        branch @c
@d:     inx
        stx tlen
        lda #ST_OK
        jmp reply

.ifdef RESIDENT
        .segment "RES"
nirq:   .res 2
rstate: .byte 0                 ; 0 = hunting for $7E, 1 = in a frame
resc:   .byte 0                 ; nonzero: previous byte was $7D
ridx:   .byte 0                 ; bytes stored in rxbuf
rlen:   .byte 0                 ; length of the completed frame
ftmp:   .byte 0
mid1:   .byte 0                 ; machine id bytes captured at install
mid2:   .byte 0
.ifdef DEBUGRX
nbyt:   .byte 0
ring:   .res 16
.endif
nrx:    .res 2
nbad:   .res 2
callsp: .byte 0                 ; S at CALL (callfault unwinds to it)
incall: .byte 0                 ; nonzero while CALLed code runs
irqlc:  .res 2                  ; RDLCBNK2, RDLCRAM at IRQ entry
oldbrk: .res 2                  ; BRKV before install (the Monitor)
nfault: .byte 0                 ; faults recorded since install
parked: .byte 0                 ; 1 while reshook waits for RESUME
resume: .byte 0                 ; RESUME mode (1 warm, 2 jump)
rsaddr: .res 2
frec:   .res 16                 ; last fault record (cmd_fault)
        .segment "RESBSS"
zpsave: .res ZPLEN
rxbuf:  .res MAXLEN + 6
txbuf:  .res MAXLEN + 6
mon_end:
.else
        .segment "RODATA"
.ifndef DISKLESS
banner: .byte "A2MON 1 READY (SSC SLOT ", '0'+SLOT, ", 9600 8N1)", $0D, 0
mbdata: .byte "A2LB", 2, 0, 0, 1, "A2MON"
mbdata_len = * - mbdata

.endif
        .segment "DATA"
.ifdef DISKLESS
entrysp: .res 1
oldcmd: .res 1
oldctrl: .res 1
exiting: .res 1
zpsave: .res ZPLEN
reqcrc: .res 2
.else
callsp: .byte 0                 ; S at CALL (BRK hook unwinds to it)
bootpage: .byte 0               ; nonzero: BOOT this $Cn page after replying
mliparm: .res 64
auxzp:  .res 8
.endif
rstate: .byte 0
resc:   .byte 0
ridx:   .byte 0
rlen:   .byte 0
ftmp:   .byte 0
.ifdef STREAMCRC
bodyend: .res 1
.endif
nrx:    .res 2
nbad:   .res 2
rxbuf:  .res MAXLEN + 6
txbuf:  .res MAXLEN + 6
.ifdef DASHBOARD
        .include "a2top.inc"
.ifdef BAUD_SWITCH
        .include "baud.inc"
.endif
.ifdef NATIVE_IPV4
        .include "net.inc"
.endif
.ifdef HIGHSPEED
        .include "hs.inc"
.endif
        .segment "SCREEN"
.endif
mon_end:
.if .defined(HIGHSPEED) .and .defined(NATIVE_TCP)
        .export start, mon_end, top_saved, packet_buffer, tcp_slots, tcp_state, http_data, http_data_second
        .exportzp hs_src, hs_tick, ptr, ip_sumlo, ip_sumhi, ip_limit, zb_dst
        .assert mon_end <= $B800, lderror, "combined monitor reaches BASIC reserved high RAM"
.endif
.endif
