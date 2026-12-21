; b59tb.s -- A2-2134/A2-2932: the kernel loader's read of an uncached zone
; goes straight into its io_buffer, for the VFS bank of the direct kernel
; (llvm-mos GNU syntax: the C of this took 330+ bytes, the bank had ~250).
;
; const uint8_t *pd_zone_src(uint32_t z, uint16_t inblk)  -- pdos.h, pdos.c
;   z A:X:rc2:rc3, inblk rc4:rc5; result rc2:rc3 (llvm-mos ABI, b59asm.s).
;   Tail-calls mx_cache_get(&pd.fs, z) unless the READ being served
;   (pdos.c file/xbuf/xreq/xdone) is the kernel loader's: a loader fd
;   (PD_F_EXEC), a page-aligned destination xbuf + xdone (A2-2932: the
;   loader asks for 1 KB into its 1 KB io_buffer; a zone already moved is
;   fine), the zone's first block (inblk 0) with at least 1 KB still
;   requested (pdos.c then takes the zone in one piece, up to EOF), and zone
;   z not in the zone cache (a cached zone may be dirty, newer than the
;   volume). Then it reads volume blocks z * 2 and z * 2 + 1 into xbuf +
;   xdone and returns PD_IN_XFER (so pdos.c's src + inblk is PD_IN_XFER,
;   which pd_cout skips), or NULL on a driver error. The firmware writes
;   only inside the buffer the READ asked for.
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
tb_08:  .byte   SP_BOUNCE >> 8  ; the bounce buffer's page, put back after

        .section .bss.pd_zone_src,"aw",@nobits
tb_z:   .zero   4
tb_hi:  .zero   1               ; this read's destination page (set per call;
                                ; bss, so the bank's loaded image never moves)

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
        lda     xbuf            ; destination xbuf + xdone page-aligned
        ora     xdone           ; (xdone moves in whole zones here)
        bne     cache
        lda     ZR4             ; inblk 0: the zone's first block
        ora     ZR5
        bne     cache
        lda     xreq+1          ; (xreq - xdone) >> 8, xdone's low byte 0:
        sec                     ; the whole zone, 1 KB, still to move. The
        sbc     xdone+1         ; firmware writes whole blocks, and a READ
        cmp     #4              ; may touch only the bytes it moves (the
        bcc     cache           ; kernel keeps live state in XFER_BUF past
        lda     xbuf+1          ; a short chunk: a 512-byte write there
        clc                     ; broke /etc/rc, A2-2134)
        adc     xdone+1
        sta     tb_hi
        ldy     #8              ; a loader fd
        lda     (file),y
        and     #PD_F_EXEC
        beq     cache
        lda     ZR3             ; block = z * 2 + 1: 24 bits only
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
        asl     tb_z            ; the zone's first block z * 2, in tb_z
        rol     tb_z+1
        rol     tb_z+2
1:      lda     #<tb_hi
        ldx     #>tb_hi
        jsr     opnd
        lda     tb_z
        sta     ZR8
        lda     tb_z+1
        sta     ZR9
        lda     tb_z+2
        sta     ZR10
        ldx     #P1X_SPREAD
        jsr     P1_MAINCALL     ; firmware -> the buffer; C = driver error
        php
        lda     #<tb_08
        ldx     #>tb_08
        jsr     opnd
        plp
        bcs     7f
        inc     tb_z            ; the zone's 2nd block (z * 2 is even),
        inc     tb_hi           ; 512 bytes on; done when tb_z is even
        inc     tb_hi
        lda     tb_z
        lsr     a
        bcs     1b
        lda     #2              ; PD_IN_XFER - inblk = $0201
        sta     ZR3
        lda     #1
        sta     ZR2
        rts
7:      stz     ZR2             ; NULL: a driver error
        stz     ZR3
        rts

; b59_copy_out(guest = UP_BUFHI, src = the byte at X:A, 1)
opnd:   sta     ZR4
        stx     ZR5
        lda     #1
        sta     ZR6
        stz     ZR7
        lda     #<UP_BUFHI
        ldx     #>UP_BUFHI
        jmp     b59_copy_out
