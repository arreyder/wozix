/* P1_MAINCALL and the bulk copy read the selected bank from main zero
 * page: $52 is the live one, $53 the tmpfs and $54 the VFS (A2-1108).
 * The global VFS lock serializes this scoped override. Each nested copy
 * selects the tmpfs in the bulk IRQ shadow before enabling IRQs. Restore
 * the live bank and the Main pseudo-registers before returning. */
        .section .bss.zpsave,"aw",@nobits
zpsave:
        .skip 32

        .section .entry,"ax",@progbits
        .globl backend_entry
backend_entry:
        tay
        ldx #31
1:      lda 0,x
        sta zpsave,x
        dex
        bpl 1b
        lda #0
        sta 0
        lda #0xc0
        sta 1
        ldx $53
        stx $52
        tya
        jsr backend_call
        tay
        ldx #31
2:      lda zpsave,x
        sta 0,x
        dex
        bpl 2b
        ldx $54
        stx $52
        tya
        rts
