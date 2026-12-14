/* P1_MAINCALL uses a fixed immediate when returning to auxiliary RAM.
 * The global VFS lock serializes this scoped override. Each nested copy
 * selects Bank 58 in the bulk IRQ shadow before enabling IRQs. Restore
 * both selectors and the Main pseudo-registers before returning. */
#define TMPFS_P1_BANK 0x015a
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
        ldx #58
        stx TMPFS_P1_BANK
        stx TMPFS_BULK_BANK
        tya
        jsr backend_call
        tay
        ldx #31
2:      lda zpsave,x
        sta 0,x
        dex
        bpl 2b
        ldx #59
        stx TMPFS_P1_BANK
        stx TMPFS_BULK_BANK
        tya
        rts
