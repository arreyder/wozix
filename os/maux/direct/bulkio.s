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
        sta BULK_PAGES        ; A = high byte of the 16-bit count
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
        stz K_CPY_ERR
        rts
vfs_firmware:
        jmp (P1_VTAB,x)

; File I/O uses the same engine between the main disk buffer and the user
; bank. A:Y is the validated byte count and X selects the direction.
; Main mapping and I=1 are required on entry and restored on return.
; A2-4153: file_copy setup lives in the bank-1 island (b1_file_copy)
; to free $E100-page room for the short-copy fast path in `copy:`. The
; island routine returns through `copy:` and restores the entry LC
; bank from the $C011 byte pushed here.
file_copy:
        sta BULK_PAGES
        lda $C011
        pha
        bit $C08B
        bit $C08B
        jmp B1_FILE_COPY

; A2-4063: the x4-unrolled loop lives in the LC bank 1 island
; (bank1_bulk.inc). Select bank 1 RAM with I=1, prepare the window there,
; map it here (the island selects no softswitch), allow IRQs only while the
; mapping is live, and restore the entry LC bank (RAM read+write either way:
; this page executes from LC RAM and writes BULK_BANK). A zero count
; returns before the bank select (A2-4066).
        .ifndef A2_TMPFS
        .res 13                 ; keep `copy:` at BULK_COPY in both builds
        .endif
copy:   .assert * = BULK_COPY, lderror, "bulk copy address"
        tya
        ora BULK_PAGES
        beq @zret
        lda BULK_PAGES
        bne @big
        cpy #146
        bcs @big
        ; A2-4153: short single-piece copies (the 32-byte RW_CHUNK
        ; pieces from b59stub) stay in this page: the island setup +
        ; two bank selects cost a flat ~79 cycles over main for
        ; <=145 B (a2emu65 --cycles, A2-4153). Patch the byte-loop
        ; operands from K_CPY_PROC/K_CPY_MAIN, take the same mapped
        ; window, and rejoin the shared tail. X=4 marks the path at
        ; @start (the arms preserve X; the island path has X=0/2).
        lda $C011
        pha
        tya
        eor #$FF
        inc
        sta BULK_KCPY_LEN       ; first = -low mod 256 (X wrap ends piece)
        lda BULK_KCPY_PROC,x
        sec
        sbc BULK_KCPY_LEN
        sta @sld+1
        lda BULK_KCPY_PROC+1,x
        sbc #0
        sta @sld+2
        txa
        eor #2
        tax
        lda BULK_KCPY_PROC,x
        sec
        sbc BULK_KCPY_LEN
        sta @sst+1
        lda BULK_KCPY_PROC+1,x
        sbc #0
        sta @sst+2
        sec
        php
        cpx #0
        beq @write
        bra @read
@zret:  rts
@big:   lda $C011               ; bit 7 = bank 2 selected on entry
        pha
        bit $C08B
        bit $C08B
        lda BULK_PAGES
        jsr B1_BULK_SETUP       ; C=1: zero count; else X = destination
        bcs @out
        php
        cpx #0
        beq @write
@read:  lda #BULK_READ_AUX
        sta BULK_MODE
        sta $C003
        bra @start
@write: lda #BULK_WRITE_AUX
        sta BULK_MODE
        sta $C005
@start: plp
        bcs @sloop
        cli
        jsr B1_BULK_LOOP
@tail:  sei
        sta $C002
        sta $C004
        stz BULK_MODE
@out:   .assert * = BULK_OUT, lderror, "bulk out address"
        pla
        bpl :+
        bit $C083
        bit $C083
:
@ret:   rts
@sloop: cli
        ldx BULK_KCPY_LEN
@sld:   lda $FFFF,x
@sst:   sta $FFFF,x
        inx
        bne @sld
        bra @tail
