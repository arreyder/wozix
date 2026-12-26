; Direct kernel main-context IRQs and Bank-59 transfers.
        .setcpu "65C02"
        .include "kbind.inc"
        .include "../vfs/vfsp1.inc"
        .include "bulkio.inc"

        .assert * = BULK_IRQ, lderror, "bulk IRQ address"
bulk_irq_entry:
        jmp irq
        .assert * = BULK_VFS, lderror, "bulk VFS address"
        jmp vfs_copy
        .assert * = BULK_FILE, lderror, "bulk file address"
        jmp file_copy

        .assert * = BULK_IRQ_EXIT, lderror, "bulk IRQ exit address"
        jmp irq_return

; The real hardware frame stays in Main page 1. Before entering the
; ordinary Main shim, make its code and the current process visible.
irq:    pha
        lda BULK_MODE
        beq @main
        sta $C002
        sta $C004
        lda K_CURBANK
        sta $C073
@main:  pla
        jmp K_MAIN_IRQ_SHIM

; The Main shim branches here before popping registers. Its IRQ hook can
; have changed the selected bank, so restore it first and resume with RTI.
irq_return:
        lda BULK_BANK
        sta $C073
        lda BULK_MODE
        bpl :+
        sta $C003
:       asl
        bpl :+
        sta $C005
:       ply
        plx
        pla
        rti

; P1_MAINCALL supplies X = operation, bank 59 and Main mapping. Its
; callers validate the buffer ranges. A is the high byte of the count and
; K_CPY_LEN the low byte (A=K_CPY_LEN=0 is a no-op); copy enables IRQs
; before looping and uses BULK_MODE for the IRQ handler, so the whole
; 16-bit count runs in one window. SmartPort firmware keeps I set.
vfs_copy:
        .ifdef A2_TMPFS
        .export tmpfs_cpx_bank
tmpfs_cpx_bank = * + 1          ; the tmpfs bank, zero page $53 (A2-1108);
        cpx $53                 ; A2K_TMPFS_NONE ($FF) when disabled, so
                                ; this can never match X=0/2/4/6 (A2-1122)
        bne :+
        stx $C073
        jmp P1_AUXCALL
:
        .endif
        cpx #P1X_SPREAD
        bcs vfs_firmware
        sta pages               ; A = high byte of the 16-bit count
        .ifdef A2_TMPFS
        .export tmpfs_bulk_bank
tmpfs_bulk_bank = * + 1         ; the live bulk bank, zero page $52
        .endif
        lda $52                 ; the live bulk bank (A2-1108)
        .ifdef A2_TMPFS
        sta $C073
        .endif
        sta BULK_BANK
        ldy K_CPY_LEN           ; Y = low byte of the count
        jsr copy
@finish: stz K_CPY_ERR
        rts
vfs_firmware:
        jmp (P1_VTAB,x)

; File I/O uses the same engine between the main disk buffer and the user
; bank. A:Y is the validated byte count and X selects the direction.
; Main mapping and I=1 are required on entry and restored on return.
file_copy:
        sta pages
        lda K_CURBANK
        sta BULK_BANK
        sta $C073
        lda K_PRC_USER_PTR
        sta K_CPY_PROC
        lda K_PRC_USER_PTR+1
        sta K_CPY_PROC+1
        lda #<K_PMLI_XFER_BUF
        sta K_CPY_MAIN
        lda #>K_PMLI_XFER_BUF
        sta K_CPY_MAIN+1
        lda $C018
        pha
        sta $C000
        jsr copy
        pla
        bpl :+
        sta $C001
:       clc
        rts

; Use private operands/length to survive a tick which uses the ordinary
; kernel copy primitives. IRQs are allowed only after the mapping is live.
copy:   cpy #0
        bne :+
        dec pages
        bmi @done
:       ; Start X at -length(low), and compensate both bases once.
        ; X wraps exactly at the end of the first piece and each full page.
        tya
        eor #$FF
        inc
        sta first
        lda K_CPY_PROC,x
        sec
        sbc first
        sta @load+1
        lda K_CPY_PROC+1,x
        sbc #0
        sta @load+2
        txa
        eor #2
        tax
        lda K_CPY_PROC,x
        sec
        sbc first
        sta @store+1
        lda K_CPY_PROC+1,x
        sbc #0
        sta @store+2
        cpx #0
        beq @write
        lda #BULK_READ_AUX
        sta BULK_MODE
        sta $C003
        bra @start
@write: lda #BULK_WRITE_AUX
        sta BULK_MODE
        sta $C005
@start: ldx first
        cli
@load:  lda $FFFF,x
@store: sta $FFFF,x
        inx
        bne @load
        inc @load+2
        inc @store+2
        dec pages
        bpl @load
        sei
        sta $C002
        sta $C004
        stz BULK_MODE
@done:  rts
pages:  .byte 0
first:  .byte 0
