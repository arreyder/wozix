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
; The vector table is first so the kernel's fixed B1_* addresses
; ($D000/$D003/$D006) stay put; check-bank1-map.py verifies that the vectors
; jump to the three entries below and that direct.equ's constants agree.
;
; The three routines are the A2-1077 T1 procmli2.s cluster, moved verbatim
; except for the K_-prefixed flat symbols from kbind.inc. The hosted build
; keeps src/kernel/procmli2.s; the direct kernel patch removes it.

        .include "kbind.inc"

        .segment "VEC"
        .export b1_vec
b1_vec:
        jmp     b1_dup2_set            ; $D000 = B1_DUP2_SET
        jmp     b1_dup2                ; $D003 = B1_DUP2
        jmp     b1_fdstat              ; $D006 = B1_FDSTAT

        .segment "CODE"
        .export b1_dup2_set, b1_dup2, b1_fdstat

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
        sta     K_P_TMP2
        jsr     K_PRC_INC_OBJ_A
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
        lda     K_OFT_TYPE,x           ;OFT slot: its type tag
@dev:   jsr     K_PRC_RET_OK_A
@fail:  rts
