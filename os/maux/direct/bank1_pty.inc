;---------------------------------------------------------------
; A2-1381 PTY island bodies: the open and the master-write line
; discipline for /dev/pty0..3 + /dev/ptym0..3 (Step 1 of
; P1-FIRSTCLASS-REMOTE-TERMINALS-PTYS). Reached from flat code
; through B1_CALL at the appended vectors $D021/$D024
; (bank1.s). The slave read and the close are flat (procmli.s
; PRC_PTY_RD, procfd2.s PRC_PTY_DEC); ^C delivery stays in the
; segment (flat PRC_PTY_SIGINT) because it must select BANKSEL
; -- forbidden here (check-bank1-map RULES).
;
; A pair is two ordinary pipe slots (PTY_S2M / PTY_M2S, flat
; state in process.s), allocated at the first open of either
; end. Canonical discipline runs on the master's writes (the
; keyboard): accepted bytes append to the M2S ring, PTY_CMT
; counts the committed prefix a canonical slave may read, ^D
; commits mid-line or posts the one-shot EOF at an empty line,
; erase drops the last uncommitted ring byte, ^C signals the
; pair's foreground pid and flushes the forming line. ^C is a
; signal in every mode (the console rule, tty7.s); raw mode
; passes every other byte through. ECHO paints accepted bytes
; back into the S2M ring.
; (comment style note: ca65 ';' only -- no '*' comments here)
;---------------------------------------------------------------

;-- B1_PTY_SYNC -- mirror PTY_MREF/PTY_SREF (X = pair) into the
;-- pipes' RREFS/WREFS zero tests. Flat callers reach it through
;-- the PRC_PTY_SYNC B1_CALL trampoline (procdev.s); the open
;-- below calls it directly. Moved off flat for the 512 B floor
;-- (A2-1381 measured 478 B free with it flat).
b1_pty_sync:
        lda     K_PTY_MREF,x
        beq     @m0
        ldy     K_PTY_S2M,x
        lda     #1
        sta     K_PIPE_RREFS,y
        ldy     K_PTY_M2S,x
        sta     K_PIPE_WREFS,y
        bra     @s
@m0:    ldy     K_PTY_S2M,x
        lda     #0
        sta     K_PIPE_RREFS,y
        ldy     K_PTY_M2S,x
        sta     K_PIPE_WREFS,y
@s:     lda     K_PTY_SREF,x
        beq     @s0
        ldy     K_PTY_M2S,x
        lda     #1
        sta     K_PIPE_RREFS,y
        ldy     K_PTY_S2M,x
        sta     K_PIPE_WREFS,y
        rts
@s0:    ldy     K_PTY_M2S,x
        lda     #0
        sta     K_PIPE_RREFS,y
        ldy     K_PTY_S2M,x
        sta     K_PIPE_WREFS,y
        rts

;-- B1_PTY_OPEN -- IN: K_PTY_WHDL = FD_PTYM0+n / FD_PTYS0+n
;-- (procfile3.s :devfd via PRC_PTY_OPEN, which stores it there
;-- because B1_CALL clobbers A on entry). OUT: carry clear, A =
;-- OFT index;
;-- or carry set, error posted. P_FD is not touched.
b1_pty_open:
        lda     K_PTY_WHDL        ;B1_CALL clobbered A on entry
        cmp     #K_FD_PTYM0
        bcc     @inval
        cmp     #K_FD_PTYS0
        bcc     @mast
        cmp     #K_FD_PTYS0+4
        bcs     @inval
        sec
        sbc     #K_FD_PTYS0
        ldx     #K_OFT_PTYS
        stx     K_PTY_DIR
        bra     @pair
@mast:  sec
        sbc     #K_FD_PTYM0
        ldx     #K_OFT_PTYM
        stx     K_PTY_DIR
@pair:  sta     K_PTY_PAIR
;-- A2-1533: one end of each direction per pair, like a real tty.
;-- Without this, a second master or slave open succeeds and two
;-- sessions share the pair's rings (inetd's telnet child landed on
;-- the console shell's pair): pty_open_any's whole busy contract
;-- (A2-1381) rests on the open failing here. Same direction only:
;-- the master and the slave are meant to coexist.
        ldx     K_PTY_PAIR
        lda     K_PTY_DIR
        cmp     #K_OFT_PTYS
        beq     @slvref
        lda     K_PTY_MREF,x
        bra     @refd
@slvref: lda     K_PTY_SREF,x
@refd:  beq     @fresh
        lda     #K_ERR_AGAIN
        jsr     K_PRC_FAIL_A
        sec
        rts
@fresh: ldx     #1
@scan:  lda     K_OFT_TYPE,x
        beq     @found
        inx
        cpx     #K_OFT_COUNT
        bne     @scan
        lda     #K_ERR_NFILE
        jsr     K_PRC_FAIL_A
        sec
        rts
@inval: lda     #K_ERR_INVAL
        jsr     K_PRC_FAIL_A
        sec
        rts
@found: stx     K_PTY_WOFT
        ldx     K_PTY_PAIR
        lda     K_PTY_S2M,x
        bne     @have
        ldy     #0
        ldx     #1
@cnt:   cpx     #K_PIPE_COUNT+1
        beq     @cntok
        lda     K_PIPE_USED,x
        bne     @cntx
        iny
@cntx:  inx
        bra     @cnt
@cntok: cpy     #2
        bcs     @pipes
        lda     #K_ERR_AGAIN
        jsr     K_PRC_FAIL_A
        sec
        rts
@pipes: jsr     K_PRC_ALLC_PIPE
        ldx     K_PTY_PAIR
        lda     K_P_PIPE
        sta     K_PTY_S2M,x
        jsr     K_PRC_ALLC_PIPE
        ldx     K_PTY_PAIR
        lda     K_P_PIPE
        sta     K_PTY_M2S,x
        lda     #7
        sta     K_PTY_MODE,x
        lda     #80
        sta     K_PTY_COLS,x
        lda     #24
        sta     K_PTY_ROWS,x
        stz     K_PTY_CMT,x
        stz     K_PTY_EOF,x
        stz     K_PTY_FG,x
@have:  ldx     K_PTY_WOFT
        lda     K_PTY_DIR
        sta     K_OFT_TYPE,x
        lda     K_PTY_PAIR
        sta     K_OFT_PIPE,x
        lda     #1
        sta     K_OFT_REFCNT,x
        stz     K_OFT_REFNUM,x
        stz     K_OFT_IOBUF,x
        ldx     K_PTY_PAIR
        lda     K_PTY_DIR
        cmp     #K_OFT_PTYS
        beq     @slv
        inc     K_PTY_MREF,x
        bra     @sync
@slv:   inc     K_PTY_SREF,x
@sync:  jsr     K_PRC_PTY_SYNC
        lda     K_PTY_WOFT
        clc
        rts

;-- b1_pty_putb -- append K_PTY_WB to pipe K_PTY_WPIPE (one
;-- BankCopy byte into the ring page, then WRP/BYTES advance).
;-- Caller checked room.
b1_pty_putb:
        lda     #K_BC_KIND_MAIN
        sta     K_BC_SRCKIND
        lda     #<K_PTY_WB
        sta     K_BC_SRCADDR
        lda     #>K_PTY_WB
        jsr     K_BC_SRCHZ
        lda     #K_BC_KIND_BANK
        sta     K_BC_DSTKIND
        ldx     K_PTY_WPIPE
        lda     K_PIPE_WRP,x
        sta     K_BC_DSTADDR
        lda     K_PTY_WPIPE
        sec
        sbc     #1
        clc
        adc     #>K_PPP_RNG_BASE
        jsr     K_BC_DSTHZ
        lda     #1
        jsr     K_BC_LENZ
        jsr     K_BankCopy
        ldx     K_PTY_WPIPE
        inc     K_PIPE_WRP,x
        inc     K_PIPE_BYTES,x
        rts

;-- b1_pty_echo -- paint A into the S2M ring if ECHO is set and
;-- it has room (echo never blocks the typer).
b1_pty_echo:
        pha
        ldx     K_PTY_PAIR
        lda     K_PTY_MODE,x
        and     #K_TMD_ECHO
        beq     @noecho
        lda     K_PTY_S2M,x
        tax
        lda     K_PIPE_BYTES,x
        cmp     #250
        bcs     @noecho
        pla
        sta     K_PTY_WB
        ldx     K_PTY_PAIR
        lda     K_PTY_S2M,x
        sta     K_PTY_WPIPE
        jmp     b1_pty_putb
@noecho:
        pla
        rts

;-- B1_PTY_WRMS -- the master write (procmli3.s :ptymw via
;-- PRC_PTY_WRMS). PRC_PARM is copied in. Returns short when
;-- the M2S ring fills; blocks (whole-write retry) when it is
;-- full at entry; ERR_PIPE with no slave open. Byte fetch is
;-- PRDPAR_BYTE (the tty.s single-byte path); PTYW cell state
;-- travels in the flat PTY_W* cells, registers are scratch.
b1_pty_wrms:
        ldx     K_PTY_PAIR
        lda     K_PTY_M2S,x
        tax
        lda     K_PIPE_RREFS,x
        bne     @alive
        lda     #K_ERR_PIPE
        jmp     K_PRC_FAIL_A
@alive: stz     K_PTY_WIDX
        stz     K_PTY_WIDX+1
        stz     K_PTY_WN
        stz     K_PTY_WN+1
@next:  lda     K_PTY_WN
        cmp     K_PRC_PARM+K_MLI_REQLO
        bne     @more
        lda     K_PTY_WN+1
        cmp     K_PRC_PARM+K_MLI_REQHI
        bne     @more
        jmp     @done
@more:  ldx     K_PTY_PAIR
        lda     K_PTY_M2S,x
        tax
        lda     K_PIPE_BYTES,x
        cmp     #255
        bcc     @fetch
        lda     K_PTY_WN
        ora     K_PTY_WN+1
        bne     @shortw
        txa                             ; X = the M2S pipe, not the pair
        clc
        adc     #K_PIPE_WR_CHAN
        jmp     K_NB_BLCK               ;A2-3525: honor O_NONBLOCK on master writes
@shortw:
        jmp     @done
@fetch: clc
        lda     K_PRC_PARM+K_MLI_BUFLO
        adc     K_PTY_WIDX
        sta     K_P_PTR1
        lda     K_PRC_PARM+K_MLI_BUFHI
        adc     K_PTY_WIDX+1
        sta     K_P_PTR1+1
        jsr     K_PRDPAR_BYTE
        lda     K_PRC_BYTE
        sta     K_PTY_WB
        inc     K_PTY_WIDX
        bne     @adv
        inc     K_PTY_WIDX+1
@adv:   inc     K_PTY_WN
        bne     @disp
        inc     K_PTY_WN+1
@disp:  lda     K_PTY_WB
        cmp     #3
        bne     @notsig
        jmp     @sigint
@notsig:
        bit     K_LDR_INT               ; A2-2451: a key after a ^C
        bpl     @nopost                 ; spends its PTY loader post
        stz     K_LDR_INT               ; (kdevblk.s PTY_SIGINT_SG)
@nopost:
        ldx     K_PTY_PAIR
        lda     K_PTY_MODE,x
        and     #K_TMD_ICANON
        beq     @append
        lda     K_PTY_WB
        cmp     #4
        beq     @cntd
        cmp     #$7F
        beq     @erase
        cmp     #8
        beq     @erase
@append:
        ldx     K_PTY_PAIR
        lda     K_PTY_M2S,x
        sta     K_PTY_WPIPE
        jsr     b1_pty_putb
        ldx     K_PTY_PAIR
        lda     K_PTY_MODE,x
        and     #K_TMD_ICANON
        beq     @cmit
        lda     K_PTY_WB
        cmp     #$8D
        beq     @cmit
        cmp     #$0A
        bne     @echo1
@cmit:  ldx     K_PTY_PAIR
        lda     K_PTY_M2S,x
        tax
        lda     K_PIPE_BYTES,x
        ldx     K_PTY_PAIR
        sta     K_PTY_CMT,x
@echo1: lda     K_PTY_WB
        jsr     b1_pty_echo
        jmp     @next
@cntd:  ldx     K_PTY_PAIR
        lda     K_PTY_M2S,x
        tax
        lda     K_PIPE_BYTES,x
        ldx     K_PTY_PAIR
        cmp     K_PTY_CMT,x
        beq     @eofpost
        sta     K_PTY_CMT,x
        jmp     @next
@eofpost:
        lda     #1
        sta     K_PTY_EOF,x
        jmp     @next
@erase: ldx     K_PTY_PAIR
        lda     K_PTY_M2S,x
        tax
        lda     K_PIPE_BYTES,x
        ldx     K_PTY_PAIR
        cmp     K_PTY_CMT,x
        bne     @doerase
        jmp     @next
@doerase:
        lda     K_PTY_M2S,x
        tax
        dec     K_PIPE_WRP,x
        dec     K_PIPE_BYTES,x
        lda     #8
        jsr     b1_pty_echo
        lda     #$20
        jsr     b1_pty_echo
        lda     #8
        jsr     b1_pty_echo
        jmp     @next
@sigint:
        jsr     K_PRC_PTY_SIGINT
        ldx     K_PTY_PAIR
        lda     K_PTY_M2S,x
        tax
        lda     K_PIPE_BYTES,x
        ldx     K_PTY_PAIR
        sec
        sbc     K_PTY_CMT,x
        beq     @flushdone
        sta     K_PTY_WB
        ldx     K_PTY_PAIR
        lda     K_PTY_M2S,x
        tax
        lda     K_PIPE_BYTES,x
        sec
        sbc     K_PTY_WB
        sta     K_PIPE_BYTES,x
        lda     K_PIPE_WRP,x
        sec
        sbc     K_PTY_WB
        sta     K_PIPE_WRP,x
@flushdone:
        lda     #'^'
        jsr     b1_pty_echo
        lda     #'C'
        jsr     b1_pty_echo
        jmp     @next
@done:  lda     K_PTY_WN
        sta     K_PRC_PARM+K_MLI_TRANSLO
        lda     K_PTY_WN+1
        sta     K_PRC_PARM+K_MLI_TRANSHI
        jsr     K_PCPO_MLIPARM
        ldx     K_PTY_PAIR
        lda     K_PTY_M2S,x
        clc
        adc     #K_PIPE_RD_CHAN
        jsr     K_SCH_WAKEUP
        jsr     K_PRC_SEL_CRBNK
        rts
