; b59stub.s -- A2-568 Bank-59-side copy and SmartPort hooks (llvm-mos GNU
; assembler syntax, linked INTO the Bank-59 image; see vfsp1.inc for the
; Main-side page-1 primitives they call).
;
; These run aux-mapped (Bank-59 context: ALTZP=0, $C073=59, RAMRD=RAMWRT=
; aux, I=1, 80STORE off -- vfs_call forces it). Every Main access goes
; through P1_MAINCALL in page 1, one RW_CHUNK piece per call, which opens
; an interrupt gap under the Main mapping before each piece.
;
; llvm-mos C ABI (vfs_disp.h, A2-557/A2-563):
;   int b59_copy_in (void *ctx, void *dst_b59, uint16_t guest_src, uint16_t len);
;       ctx rc2:rc3 (ignored), dst rc4:rc5, guest A:X, len rc6:rc7
;   int b59_copy_out(void *ctx, uint16_t guest_dst, const void *src_b59, uint16_t len);
;       ctx rc2:rc3 (ignored), guest A:X, src rc4:rc5, len rc6:rc7
;   int b59_read_blk512 (void *ctx, uint32_t blk, uint8_t *buf);
;   int b59_write_blk512(void *ctx, uint32_t blk, const uint8_t *buf);
;       ctx rc2:rc3 (ignored), blk A (lo), X, rc4, rc5 (hi), buf rc6:rc7
;   return A:X = 0 ok, 1 fault/error (nothing copied on a range fault).
; Clobbers A, X, Y and rc4..rc19 (caller-saved in the llvm-mos ABI; the
; copy hooks leave rc4..rc7 intact, the block hooks reuse them).
; Preserves rc0/rc1, rc2/rc3, rc20..rc31, K_CPY_PROC..K_CPY_ERR ($F7-$FC),
; I and D, and leaves $C073=59 with RAMRD=RAMWRT=aux.
; Ranges: guest and Bank-59 pointers must satisfy $0200 <= p and
; p + len <= $C000 (no wrap); block numbers must fit 24 bits.

        .set ZR4, 0x04
        .set ZR5, 0x05
        .set ZR6, 0x06
        .set ZR7, 0x07
        .set ZR8, 0x08          ; Main pointer / block lo (read by up_sp_*)
        .set ZR9, 0x09          ;              / block mid
        .set ZR10, 0x0a         ; Bank-59 ptr  / block hi
        .set ZR11, 0x0b
        .set ZR12, 0x0c         ; remaining length
        .set ZR13, 0x0d
        .set ZR14, 0x0e         ; P1 vector index
        .set ZR15, 0x0f         ; bytes in this chunk
        .set ZR16, 0x10         ; scratch
        .set ZR17, 0x11         ; saved block (write path)
        .set ZR18, 0x12
        .set ZR19, 0x13
        .set K_CPY_PROC, 0xf7
        .set K_CPY_MAIN, 0xf9
        .set K_CPY_LEN, 0xfb
        .set K_CPY_ERR, 0xfc
        .ifndef P1_MAINCALL
        .set P1_MAINCALL, 0x0148 ; P1_BASE + 8 (vfsp1.inc)
        .endif
        .set P1X_COPYIN, 0      ; aux -> Main
        .set P1X_COPYOUT, 2     ; Main -> aux
        .set P1X_SPREAD, 4
        .set P1X_SPWRITE, 6
        .set RW_CHUNK, 32
        .ifndef SP_BOUNCE
        .set SP_BOUNCE, 0x0800  ; 512 B Main bounce buffer (vfsp1.inc)
        .endif

        .text
        .globl  b59_copy_in
        .globl  b59_copy_out
        .globl  b59_read_blk512
        .globl  b59_write_blk512

b59_copy_in:                    ; Main (guest A:X) -> Bank 59 (rc4:rc5)
        sta     ZR8
        stx     ZR9
        ldy     #P1X_COPYOUT
        bra     xfer
ok0:    lda     #0
        tax
        rts
fault:  lda     #1
        ldx     #0
        rts
b59_copy_out:                   ; Bank 59 (rc4:rc5) -> Main (guest A:X)
        sta     ZR8
        stx     ZR9
        ldy     #P1X_COPYIN
xfer:   lda     ZR4
        sta     ZR10
        lda     ZR5
        sta     ZR11
        lda     ZR6
        sta     ZR12
        lda     ZR7
        sta     ZR13
        ora     ZR12
        beq     ok0             ; len 0: success, nothing touched
        ldx     #ZR8
        jsr     chkw
        bcs     fault
        ldx     #ZR10
        jsr     chkw
        bcs     fault
        sty     ZR14
        ldx     #5              ; save the kernel's K_CPY_* scratch
1:      lda     K_CPY_PROC,x
        pha
        dex
        bpl     1b
2:      lda     ZR13            ; this chunk: min(len, RW_CHUNK)
        bne     3f
        lda     ZR12
        cmp     #RW_CHUNK
        bcc     4f
3:      lda     #RW_CHUNK
4:      sta     K_CPY_LEN
        sta     ZR15
        lda     ZR8
        sta     K_CPY_MAIN
        lda     ZR9
        sta     K_CPY_MAIN+1
        lda     ZR10
        sta     K_CPY_PROC
        lda     ZR11
        sta     K_CPY_PROC+1
        ldx     ZR14
        jsr     P1_MAINCALL     ; gap, then one COPYIN/COPYOUT window
        lda     K_CPY_ERR
        bne     5f
        clc
        lda     ZR8
        adc     ZR15
        sta     ZR8
        bcc     6f
        inc     ZR9
6:      clc
        lda     ZR10
        adc     ZR15
        sta     ZR10
        bcc     7f
        inc     ZR11
7:      sec
        lda     ZR12
        sbc     ZR15
        sta     ZR12
        bcs     8f
        dec     ZR13
8:      lda     ZR12
        ora     ZR13
        bne     2b
        ldy     #0
        bra     9f
5:      ldy     #1
9:      phy                     ; closing gap: a zero-length COPYIN is a
        stz     K_CPY_LEN       ; no-op that still passes the P1 gap, so
        ldx     #P1X_COPYIN     ; the caller's code after us does not
        jsr     P1_MAINCALL     ; extend our last masked window
        ply
        ldx     #0              ; restore K_CPY_*
10:     pla
        sta     K_CPY_PROC,x
        inx
        cpx     #6
        bne     10b
        tya
        ldx     #0
        rts

; X = zero-page address of a pointer; length in rc12:rc13.
; C=0 if $0200 <= p and p + len <= $C000 without wrap. Clobbers A.
chkw:   lda     1,x
        cmp     #2
        bcc     1f
        lda     0,x
        clc
        adc     ZR12
        sta     ZR16
        lda     1,x
        adc     ZR13
        bcs     1f
        cmp     #0xc0
        bcc     2f
        bne     1f
        lda     ZR16
        bne     1f
2:      clc
        rts
1:      sec
        rts

bfault: lda     #1
        ldx     #0
        rts

; ---- SmartPort upcall: Main driver into the Main bounce buffer, then a
; chunked copy between the bounce buffer and the Bank-59 buffer.
b59_read_blk512:
        sta     ZR8             ; block -> rc8..rc10 for up_sp_read
        stx     ZR9
        lda     ZR5
        bne     bfault          ; block >= 2^24
        jsr     bufchk          ; bufchk uses ZR10/ZR11 as its own pointer
        bcs     bfault          ; scratch, so load blk hi AFTER it (A2-579)
        lda     ZR4
        sta     ZR10
        ldx     #P1X_SPREAD
        jsr     P1_MAINCALL
        bcs     bfault          ; driver error
        lda     ZR6             ; copy_in(dst = buf, guest = bounce, 512)
        sta     ZR4
        lda     ZR7
        sta     ZR5
        stz     ZR6
        lda     #2
        sta     ZR7
        lda     #<SP_BOUNCE
        ldx     #>SP_BOUNCE
        jsr     b59_copy_in
        jmp     rest45

b59_write_blk512:
        sta     ZR17            ; keep the block across the copy
        stx     ZR18
        lda     ZR4
        sta     ZR19
        lda     ZR5
        bne     bfault
        jsr     bufchk
        bcs     bfault
        lda     ZR6             ; copy_out(guest = bounce, src = buf, 512)
        sta     ZR4
        lda     ZR7
        sta     ZR5
        stz     ZR6
        lda     #2
        sta     ZR7
        lda     #<SP_BOUNCE
        ldx     #>SP_BOUNCE
        jsr     b59_copy_out
        cmp     #0
        bne     rest45
        lda     ZR17
        sta     ZR8
        lda     ZR18
        sta     ZR9
        lda     ZR19
        sta     ZR10
        ldx     #P1X_SPWRITE
        jsr     P1_MAINCALL
        lda     #0
        rol     a               ; A = 1 on a driver error
        ldx     #0
        jmp     rest45

; buf (rc6:rc7) must hold 512 bytes inside $0200-$BFFF
bufchk: lda     ZR6
        sta     ZR10
        lda     ZR7
        sta     ZR11
        stz     ZR12
        lda     #2
        sta     ZR13
        ldx     #ZR10
        jmp     chkw

; the block hooks changed rc4..rc7 for the inner copy; the ABI says the
; argument registers rc4..rc7 are caller-saved too, so nothing to undo,
; but keep A:X as the int result.
rest45: ldx     #0
        rts
