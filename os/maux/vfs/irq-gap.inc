; The interrupt gap inside a bank-59 call (Main mapping, I=1). A tick may copy
; keyboard input to a process, so two things must hold across it:
;   - $C073 names the current process's bank, not the VFS bank;
;   - the copy cells $F7-$FC survive: the bank-59 side loads them first and
;     opens the gap after, so a tick's own copy would redirect the pending one.
; The caller reselects the VFS bank. Y only; A is kept.
vfs_irq_gap:
        pha
        ldy #5
:       lda K_CPY_PROC,y
        sta gap_cpy,y
        dey
        bpl :-
        ldy gap_bank
        sty RWBANK
        cli
        nop
        sei
        ldy #5
:       lda gap_cpy,y
        sta K_CPY_PROC,y
        dey
        bpl :-
        pla
        rts
