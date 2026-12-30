; fake_spblk.s -- a2emu65 fake for the kernel spblk driver entries
; (A2-1159 production-mount proof). Linked at the REAL sp_read_blk512 /
; sp_write_blk512 addresses from wozbind.inc so the payload adapter's
; baked-in calls land here. Implements the spblk.inc ABI subset the
; adapter uses: A=unit (ignored), sp_buf/sp_blk cells (addresses via
; -D from wozbind.inc), 512 B block copy to/from the Aux-bank-0 disk
; window at $0200 (the harness FS image), C=0/A=0 on success.
; Scratch pointers in ZP $20-$28 (below the harness $80-$FF
; driver here); imaginary regs $00-$1F are preserved.
        .setcpu "65C02"
        .export sp_entry_read
        .segment "CODE"
sp_entry_read:
        jmp read_impl
        nop                             ; pad to the write entry (+4)
sp_entry_write:
        jmp write_impl
read_impl:
        lda #0
        sta $24                         ; direction: 0 = read
        beq copy_start                  ; Z=1 from lda #0: always taken
write_impl:
        lda #1
        sta $24                         ; direction: 1 = write
copy_start:
        ; Device block (sp_blk cell) = $26 lo / $27 hi. Split like the
        ; slot fake: blk < 94 -> Aux bank 0 FS window $0200+blk*512;
        ; blk >= 94 -> Aux bank 1 swap window $0200+(blk-94)*512
        ; (harness BI swap_start=94). Bank flag in $25.
        lda SP_BLK+1
        bne blk_big
        lda SP_BLK
        cmp #94
        bcc blk_small
        sec
        sbc #94
        sta $26
        lda #1
        sta $25
        bra blk_have
blk_big:
        lda SP_BLK
        sta $26
        lda #1
        sta $25
        bra blk_have
blk_small:
        lda SP_BLK
        sta $26
        lda #0
        sta $25
blk_have:
        lda #0
        sta $27
        lda $26
        asl a
        rol $27
        asl a
        rol $27
        asl a
        rol $27
        asl a
        rol $27
        asl a
        rol $27
        asl a
        rol $27
        asl a
        rol $27
        asl a
        rol $27
        asl a
        rol $27
        clc
        adc #$00
        sta $20
        lda $27
        adc #$02
        sta $21                       ; window ptr $20/$21
        lda SP_BUF
        sta $22
        lda SP_BUF+1
        sta $23                       ; buffer ptr $22/$23
        lda $25
        sta $C073                     ; Aux bank select (store trigger)
        jmp AUXCOPY                     ; LC-arena copy loop (fetch-safe
                                        ; under RAMRD/RAMWRT); RTS returns
                                        ; straight to the adapter caller
