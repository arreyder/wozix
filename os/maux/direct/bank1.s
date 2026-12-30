; bank1.s -- the Apple Language Card bank 1 island (A2-1085, P4.10b).
;
; Lives in $D000-$DFFF with Apple bank 1 selected ($C08B, $C011 bit 7 clear;
; the tree's mm.hw.equ spells this one LCBANK2_RAM -- the names are inverted,
; see docs/architecture/banked-kernel-abi.md). a2boot stages this image with
; a version-2 lcb1: record after the has_lc probe; the direct kernel never
; stages it any other way.
;
; ABI. Flat code reaches an island entry through B1_CALL (procdev.s), which
; saves the entry bank, selects $C08B, calls the inline pointer and restores
; the entry bank -- the KSEG_CALL contract with the bank select swapped. The
; syscall dispatch table (kdisp.s) points straight at the vector table: a
; user process traps with bank 1 already selected (the direct steady state),
; and the direct IRQ path never touches an LC bank, so an interrupt inside
; the island is bank-transparent.
;
; RULES for island code (enforced by check-bank1-map.py):
;   - no $C080-$C08F, $C073, ALTZP/RAMRD/RAMWRT switch selects of its own
;     (KSEG_CALL from here composes: it restores the entry bank);
;   - no $DFFB-$DFFF (KSEG's IRQ cells);
;   - flat callees run from main RAM and are bank-independent;
;   - the island must not be IRQ-reachable (the syscall path is not).
;
; The vector table is first so the kernel's fixed B1_* addresses stay put;
; check-bank1-map.py verifies that the vectors jump to the entries below and
; that direct.equ's constants agree. A2-1090 appended the PSTAT, SIGNAL,
; SIGPEND, POOL_INIT, SIG_TST, SIG_ZRO, SIG_INH and SIG_DSP vectors after
; the A2-1085 three ($D000/$D003/$D006) without moving them.
;
; The routines are the A2-1077 T1 clusters, moved verbatim except for the
; K_-prefixed flat symbols from kbind.inc (and the two softswitch operands
; that became calls to flat sched.s helpers, A2-1090). The hosted build
; keeps the src/kernel/ modules; the direct kernel patch removes them.

        .include "kbind.inc"

        .segment "VEC"
        .export b1_vec
b1_vec:
        jmp     b1_dup2_set            ; $D000 = B1_DUP2_SET
        jmp     b1_dup2                ; $D003 = B1_DUP2
        jmp     b1_fdstat              ; $D006 = B1_FDSTAT
        jmp     b1_pstat               ; $D009 = B1_PSTAT
        jmp     b1_signal              ; $D00C = B1_SIGNAL
        jmp     b1_sigpend             ; $D00F = B1_SIGPEND
        jmp     b1_pool_init           ; $D012 = B1_POOL_INIT
        jmp     b1_sig_tst             ; $D015 = B1_SIG_TST
        jmp     b1_sig_zro             ; $D018 = B1_SIG_ZRO
        jmp     b1_sig_inh             ; $D01B = B1_SIG_INH
        jmp     b1_sig_dsp             ; $D01E = B1_SIG_DSP
        jmp     b1_pty_open            ; $D021 = B1_PTY_OPEN (A2-1381)
        jmp     b1_pty_wrms            ; $D024 = B1_PTY_WRMS (A2-1381)
        jmp     b1_pty_sync            ; $D027 = B1_PTY_SYNC (A2-1381)
        jmp     b1_nice                ; $D02A = B1_NICE (A2-1619)
        jmp     b1_stat                ; $D02D = B1_STAT (A2-3860)
        .assert * = $D030, error, "B1_BULK_SETUP moved (bulkio.inc)"
        jmp     b1_bulk_setup          ; $D030 = B1_BULK_SETUP (A2-4063)
        jmp     b1_bulk_loop           ; $D033 = B1_BULK_LOOP (A2-4063)
        jmp     b1_file_copy           ; $D036 = B1_FILE_COPY (A2-4153)

        .segment "CODE"
        .export b1_dup2_set, b1_dup2, b1_fdstat
        .export b1_pstat, b1_signal, b1_sigpend, b1_pool_init
        .export b1_sig_tst, b1_sig_zro, b1_sig_inh, b1_sig_dsp
        .export b1_pool_addbank, b1_pool_release, b1_pool_syscall
        .export b1_pty_open, b1_pty_wrms, b1_pty_sync
        .export b1_nice, b1_file_copy, b1_bulk_setup, b1_bulk_loop
        .export b1_stat

        .include "bank1_pool.inc"
        .include "bank1_sig.inc"
        .include "bank1_pstat.inc"
        .include "bank1_pty.inc"
        .include "bank1_nice.inc"
        .include "bank1_stat.inc"
        .include "bank1_bulk.inc"

; PRC_DUP2_SET -- point one fd slot at an already-open object.
; IN: K_P_PID / K_P_FD = the destination, K_P_OBJ = the OFT object.
; CLOBBERS: A, X, Y, K_P_TMP2. K_P_OBJ and K_P_FD are preserved across the
; close (the stack dance). Shared by SYS_DUP2 and spawn()'s fdactions.
b1_dup2_set:
        lda     K_P_FD
        pha
        lda     K_P_OBJ
        pha
        jsr     K_PCLS_ONE_FD
        pla
        sta     K_P_OBJ
        pla
        sta     K_P_FD
        lda     K_P_OBJ
        jsr     K_PRC_INC_OBJ_A
        lda     K_P_OBJ                ;A2-1395: P_TMP2 LAST -- the increment's
        sta     K_P_TMP2               ;PTY_SYNC KSEG_CALL clobbers it
        jmp     K_PRC_SET_FDOBJ

; PRC_DUP2 -- SYS_DUP2 (9). dup2(oldfd, newfd): 2 parm bytes, returns newfd.
b1_dup2:
        lda     #2
        jsr     K_PCPI_CALLPARM
        bcc     @parmsok
        rts
@parmsok:
        lda     K_PRC_PARM+1           ;newfd range
        cmp     #8
        bcs     @badfd
        lda     K_PRC_PARM
        sta     K_P_FD
        jsr     K_PRC_CUR_FDOBJ        ;oldfd range + open, resolves it
        bcs     @fail
        sta     K_P_OBJ
        lda     K_PRC_PARM             ;dup2(fd,fd) on an open fd
        cmp     K_PRC_PARM+1
        beq     @done
        lda     K_PRC_PARM+1
        sta     K_P_FD
        jsr     b1_dup2_set
@done:  lda     K_PRC_PARM+1           ;dup2 returns newfd
        jsr     K_PRC_RET_OK_A
@fail:  rts
@badfd: lda     #K_ERR_INVAL
        jmp     K_PRC_FAIL_A

; PRC_FDSTAT -- SYS_FDSTAT (11): the kind of object in one of the caller's
; own fd slots. READ-ONLY. One parm byte, returns the table byte's meaning.
b1_fdstat:
        lda     #1
        jsr     K_PCPI_CALLPARM
        bcc     @parmsok
        rts
@parmsok:
        lda     K_PRC_PARM
        sta     K_P_FD
        jsr     K_PRC_CUR_FDOBJ
        bcs     @fail
        cmp     #K_FD_DEV_BASE
        bcs     @dev                   ;device: raw table byte
        tax
        ; A2-1381: a PTY slot answers its FD_PTY* device byte, not
        ; its OFT tag -- the high bit IS the isatty answer.
        lda     K_OFT_TYPE,x
        cmp     #K_OFT_PTYM
        beq     @ptym
        cmp     #K_OFT_PTYS
        beq     @ptys
        lda     K_OFT_TYPE,x           ;OFT slot: its type tag
        bra     @dev
@ptym:  lda     K_OFT_PIPE,x
        clc
        adc     #K_FD_PTYM0
        bra     @dev
@ptys:  lda     K_OFT_PIPE,x
        clc
        adc     #K_FD_PTYS0
@dev:   jsr     K_PRC_RET_OK_A
@fail:  rts
