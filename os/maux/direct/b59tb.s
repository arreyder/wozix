; b59tb.s -- A2-2134: the kernel loader's read of an uncached block goes
; straight into its PMLI_XFER_BUF, for the VFS bank of the direct kernel
; (llvm-mos GNU syntax: the C of this took 330+ bytes, the bank had ~250).
;
; const uint8_t *pd_zone_src(uint32_t z, uint16_t inblk)  -- pdos.h, pdos.c
;   z A:X:rc2:rc3, inblk rc4:rc5; result rc2:rc3 (llvm-mos ABI, b59asm.s).
;   Tail-calls mx_cache_get(&pd.fs, z) unless the READ being served
;   (pdos.c file/xbuf/xreq/xdone) is the kernel loader's: a loader fd
;   (PD_F_EXEC), buffer KB_XFER, exactly 512 bytes, nothing moved yet, inblk
;   block-aligned, and zone z not in the zone cache (a cached zone may be
;   dirty, newer than the volume). Then it reads volume block
;   z * 2 + inblk / 512 into KB_XFER and returns PD_IN_XFER - inblk (so
;   pdos.c's src + inblk is PD_IN_XFER, which pd_cout skips), or NULL on a
;   driver error.
;   The SmartPort upcall (P1_MAINCALL X=4, vfsp1_asm.s up_sp_read) normally
;   reads into the Main bounce buffer SP_BOUNCE ($0800), from where the VFS
;   bank copies the block into its cache and then out to the caller. Here
;   the firmware puts it where the loader takes it from (one BankCopy into
;   the child bank): the cache fill and the copy-out are gone. up_args takes
;   the buffer's high byte from its own operand UP_BUFHI (vfsp1_asm.s
;   up_bufhi, given to the link; the build checks it is that `lda #>$0800`
;   and that XFER_BUF is page-aligned). The operand names XFER_BUF for this
;   one read and is put back before return; nothing else issues a SmartPort
;   read meanwhile (I=1 here; a gap's tick never does).
; Runs in Bank-59 context like the b59stub.s hooks and reaches Main only
; through P1_MAINCALL (each piece opens the guarded interrupt gap; the
; firmware itself stays masked, A2-817). Clobbers A, X, Y, rc2..rc19;
; keeps K_CPY_PROC..K_CPY_ERR (b59_copy_out saves them).
; Fixed layouts (pinned by _Static_assert in pdos.c): pd.fs at pd+6,
; pd.fs.cache at pd+46, a slot 1032 bytes, slot.zone +0, slot.valid +4,
; pd_fd_t.flags +8, PD_F_EXEC 4; TB_SLOTS = MX_CACHE_SLOTS (from the link).

        .set ZR2, 0x02
        .set ZR3, 0x03
        .set ZR4, 0x04
        .set ZR5, 0x05
        .set ZR6, 0x06
        .set ZR7, 0x07
        .set ZR8, 0x08          ; block lo / mid / hi for up_sp_read
        .set ZR9, 0x09
        .set ZR10, 0x0a
        .set P1_MAINCALL, 0x0148
        .set P1X_SPREAD, 4
        .set SP_BOUNCE, 0x0800
        .set SLOT_SIZE, 1032
        .set PD_F_EXEC, 4

        .section .rodata.pd_zone_src,"a",@progbits
        .balign 2               ; tb_hi and tb_hi + 1 share a page
tb_hi:  .byte   KB_XFERHI       ; the loader's XFER_BUF page (from the link)
        .byte   SP_BOUNCE >> 8  ; the bounce buffer's

        .section .bss.pd_zone_src,"aw",@nobits
tb_z:   .zero   4

        .section .text.pd_zone_src,"ax",@progbits
        .globl  pd_zone_src
cache:  lda     ZR2             ; mx_cache_get(&pd.fs, z): z A:X:rc4:rc5
        sta     ZR4
        lda     ZR3
        sta     ZR5
        lda     #<(pd+6)
        sta     ZR2
        lda     #>(pd+6)
        sta     ZR3
        lda     tb_z
        ldx     tb_z+1
        jmp     mx_cache_get
pd_zone_src:
        sta     tb_z
        stx     tb_z+1
        lda     xdone           ; nothing moved yet in this READ
        ora     xdone+1
        bne     cache
        lda     xbuf            ; into the loader's XFER_BUF (page-aligned)
        bne     cache
        lda     xbuf+1
        cmp     #KB_XFERHI
        bne     cache
        lda     xreq+1          ; exactly 512 bytes: the firmware writes a
        cmp     #2              ; whole block, and a READ may touch only the
        bne     cache           ; bytes it transfers (the kernel keeps live
        lda     xreq            ; state in XFER_BUF past a short chunk: a
        bne     cache           ; 512-byte write there broke /etc/rc, A2-2134)
        lda     ZR4             ; inblk block-aligned: low 9 bits 0
        bne     cache
        lda     ZR5
        lsr     a
        bcs     cache
        sta     ZR8             ; the block within the zone (bit 9 of pos)
        ldy     #8              ; a loader fd
        lda     (file),y
        and     #PD_F_EXEC
        beq     cache
        lda     ZR3             ; block = z * 2 + bit: 24 bits only
        bne     cache
        stz     tb_z+3
        lda     ZR2
        bmi     cache           ; block past 24 bits (no SmartPort volume is)
        sta     tb_z+2
        lda     #<(pd+46)       ; in the zone cache: from there
        sta     ZR6
        lda     #>(pd+46)
        sta     ZR7
        ldx     #TB_SLOTS
2:      ldy     #4
        lda     (ZR6),y         ; valid?
        beq     4f
3:      dey
        bmi     cache           ; all 4 zone bytes match
        lda     (ZR6),y
        cmp     tb_z,y
        beq     3b
4:      clc
        lda     ZR6
        adc     #<SLOT_SIZE
        sta     ZR6
        lda     ZR7
        adc     #>SLOT_SIZE
        sta     ZR7
        dex
        bne     2b
        lda     tb_z
        asl     a
        ora     ZR8
        sta     ZR8
        lda     tb_z+1
        rol     a
        sta     ZR9
        lda     tb_z+2
        rol     a
        sta     ZR10
        lda     #2              ; the result's high byte: 2 - (inblk >> 8)
        sec
        sbc     ZR5
        pha
        lda     ZR8             ; the block, across the operand copy
        pha
        lda     ZR9
        pha
        lda     ZR10
        pha
        lda     #<tb_hi
        jsr     opnd
        pla
        sta     ZR10
        pla
        sta     ZR9
        pla
        sta     ZR8
        ldx     #P1X_SPREAD
        jsr     P1_MAINCALL     ; firmware -> XFER_BUF; C = driver error
        php
        lda     #<(tb_hi + 1)
        jsr     opnd
        plp
        pla                     ; PD_IN_XFER - inblk = $0201 - inblk:
        sta     ZR3             ; $0201 or $0001
        lda     #1
        sta     ZR2
        bcc     5f
        stz     ZR2             ; NULL: a driver error
        stz     ZR3
5:      rts

; b59_copy_out(guest = UP_BUFHI, src = the tb_hi byte at A, 1)
opnd:   sta     ZR4
        lda     #>tb_hi
        sta     ZR5
        lda     #1
        sta     ZR6
        stz     ZR7
        lda     #<UP_BUFHI
        ldx     #>UP_BUFHI
        jmp     b59_copy_out
