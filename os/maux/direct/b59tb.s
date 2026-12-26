; b59tb.s -- A2-2134/A2-2932/A2-3816: the read of an uncached block goes
; straight into its destination, for the VFS bank of the direct kernel
; (llvm-mos GNU syntax: the C of this took 330+ bytes, the bank had ~250).
;
; const uint8_t *pd_zone_src(uint32_t z, uint16_t inblk, uint16_t want)
;   z A:X:rc2:rc3, inblk rc4:rc5, want rc6:rc7; result rc2:rc3 (llvm-mos ABI,
;   b59asm.s).
;   Tail-calls mx_cache_get(&pd.fs, z) unless the READ being served
;   (pdos.c file/xbuf/xreq/xdone) has a page-aligned destination xbuf + xdone
;   (both low bytes 0, no 16-bit carry) within Main RAM, zone z is not in
;   the zone cache (a cached zone may be dirty, newer than the volume), and
;   z * 2 (+1) fits 24 bits:
;     * A2-2932 loader read: a loader fd (PD_F_EXEC), the zone's first block
;       (inblk 0), and at least 1 KB still requested (pdos.c takes the zone in
;       one piece, up to EOF). Reads volume blocks z * 2 and z * 2 + 1 into
;       xbuf + xdone (start $0200-$BC00: 1 KB below $C000).
;     * A2-3816 ordinary read: exactly one full block wanted (want 512) and
;       inblk 0 or 512. Reads volume block z * 2 + inblk / 512 into
;       xbuf + xdone (start $0200-$BE00: 512 B below $C000).
;   Either returns PD_IN_XFER - inblk (so pdos.c's src + inblk is
;   PD_IN_XFER, which pd_cout skips), or NULL on a driver error. The
;   firmware writes only inside the buffer the READ asked for: an ordinary
;   read must have n == 512, so a short/EOF tail stays on the cache path.
;   The SmartPort upcall (P1_MAINCALL X=4, vfsp1_asm.s up_sp_read) normally
;   reads into the Main bounce buffer SP_BOUNCE ($0800), from where the VFS
;   bank copies the block into its cache and then out to the caller. Here
;   the firmware puts it where the caller takes it from: the cache fill and
;   the copy-out are gone. up_args takes the buffer's high byte from its own
;   operand UP_BUFHI (vfsp1_asm.s up_bufhi, given to the link; the build
;   checks it is that `lda #>$0800` and that XFER_BUF is page-aligned). The
;   operand names the destination for this one read and is put back before
;   return; nothing else issues a SmartPort read meanwhile (I=1 here; a gap's
;   tick never does).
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
tb_want:.zero   2               ; saved want (normal: then inblk)
tb_mode:.zero   1               ; 1 = loader 2-block read, 0 = ordinary block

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
        lda     ZR6             ; save want (rc6:rc7)
        sta     tb_want
        lda     ZR7
        sta     tb_want+1
        lda     xbuf            ; destination xbuf + xdone page-aligned
        ora     xdone           ; (xdone moves in whole zones here)
        bne     cache
        lda     xbuf+1          ; destination high byte (page aligned,
        clc                     ; low bytes are 0; carry out is out of RAM)
        adc     xdone+1
        bcs     cache
        sta     tb_hi
        cmp     #2
        bcc     cache
        cmp     #$BF
        bcs     cache
        lda     ZR3             ; block = z * 2 (+1): 24 bits only
        bne     cache
        stz     tb_z+3
        lda     ZR2
        bmi     cache
        sta     tb_z+2
        lda     ZR4             ; loader: inblk 0
        ora     ZR5
        bne     normal
        lda     xreq+1          ; >= 1 KB still to move (xdone low byte 0)
        sec
        sbc     xdone+1
        cmp     #4
        bcc     normal
        ldy     #8              ; a loader fd
        lda     (file),y
        and     #PD_F_EXEC
        bne     loader
        bra     normal
cache_near:
        jmp     cache
loader: lda     tb_hi           ; a 1 KB zone needs room for two blocks
        cmp     #$BD
        bcs     cache           ; start $0200-$BC00
        lda     #1
        sta     tb_mode
        bra     cache_check
normal: lda     tb_want+1       ; ordinary block: wanted exactly 512 B
        cmp     #2
        bne     cache_near
        lda     tb_want
        bne     cache_near
        lda     ZR4             ; inblk low byte 0
        bne     cache_near
        lda     ZR5             ; inblk high byte 0 or 2 (0 or 512)
        and     #$FD
        bne     cache_near
        lda     ZR4             ; keep inblk for the result
        sta     tb_want
        lda     ZR5
        sta     tb_want+1
        stz     tb_mode
cache_check:
        lda     #<(pd+46)       ; in the zone cache: from there
        sta     ZR6
        lda     #>(pd+46)
        sta     ZR7
        ldx     #TB_SLOTS
2:      ldy     #4
        lda     (ZR6),y         ; valid?
        beq     4f
3:      dey
        bmi     cache_hit       ; all 4 zone bytes match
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
        bra     cache_miss
cache_hit:
        jmp     cache
cache_miss:
        asl     tb_z            ; the zone's first block z * 2, in tb_z
        rol     tb_z+1
        rol     tb_z+2
        lda     tb_mode
        bne     loader_loop
        lda     tb_want+1       ; inblk 512: the zone's 2nd block
        beq     normal_read
        inc     tb_z
        bne     normal_read
        inc     tb_z+1
        bne     normal_read
        inc     tb_z+2
normal_read:
        jsr     read_blk
        bcs     7f
        sec                     ; PD_IN_XFER - inblk = $0201 or $0001
        lda     #1
        sbc     tb_want
        sta     ZR2
        lda     #2
        sbc     tb_want+1
        sta     ZR3
        rts
loader_loop:
        jsr     read_blk
        bcs     7f
        inc     tb_z            ; the zone's 2nd block (z * 2 is even),
        inc     tb_hi           ; 512 bytes on; done when tb_z is even
        inc     tb_hi
        lda     tb_z
        lsr     a
        bcs     loader_loop
        lda     #2              ; PD_IN_XFER - inblk = $0201
        sta     ZR3
        lda     #1
        sta     ZR2
        rts
7:      stz     ZR2             ; NULL: a driver error
        stz     ZR3
        rts

; read block tb_z into page tb_hi; C = driver error
read_blk:
        lda     #<tb_hi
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
