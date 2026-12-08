; b59test.s -- A2-568 minimal Bank-59 handler for the MAME end-to-end test
; (llvm-mos syntax, linked at $0200 with b59stub.o by b59test.ld). Test
; scaffolding only: it plays the role of Agent 6's bank59_entry +
; mx_vfs_dispatch, using exactly the stubs the real image will link.
;
; Downcall contract it follows (binding note for Agent 6):
;   1. save Main $00-$1F to the ABI page ($B7D0, 32 B; unrolled, so the
;      masked stretch before the first copy gap stays short)
;   2. b59_copy_in(&bank59_mbox=$B7F0, guest $BF10, 16)
;   3. dispatch
;   4. b59_copy_out(guest $BF10, $B7F0, 16)
;   5. restore $00-$1F, RTS (P1_AUXCALL flips back to Main)
;
; Mailbox: [0] op, [1] status (out), [2..3] a, [4..5] b, [6..7] len,
;          [8..10] block (24-bit), [11] spare out
; Ops: 1 COPYX  copy_in(BUF<-a,len), invert, copy_out(b<-BUF,len)
;      2 SPREAD b59_read_blk512(blk,BUF), copy_out(b<-BUF,512)
;      3 SPWRT  copy_in(BUF<-a,512), b59_write_blk512(blk,BUF)
;      4 FAULTS status = number of fault cases that misbehaved
;      5 PING   status = $5A
;      6 COPYR  copy_in(BUF<-a,len), copy_out(b<-BUF,len)

        .set ZR2, 0x02
        .set ZR3, 0x03
        .set ZR4, 0x04
        .set ZR5, 0x05
        .set ZR6, 0x06
        .set ZR7, 0x07
        .set ZR20, 0x14         ; callee-saved in llvm-mos: ours to use here
        .set ZR21, 0x15         ; (the entry saved all of $00-$1F)
        .set ZPSAVE, 0xb7d0
        .set MBOX, 0xb7f0
        .set GMBOX, 0xbf10
        .set BUF, 0x4000

        .section .b59entry,"ax",@progbits
        .globl  b59test_entry
b59test_entry:                  ; pinned $0200 vector (like bank59_entry)
        jmp     b59test_main

        .text
b59test_main:                   ; save $00-$1F, unrolled: 224 cycles
        .set    i, 0
        .rept   32
        lda     i
        sta     ZPSAVE+i
        .set    i, i+1
        .endr
        lda     #<MBOX          ; mailbox in
        sta     ZR4
        lda     #>MBOX
        sta     ZR5
        lda     #16
        sta     ZR6
        stz     ZR7
        lda     #<GMBOX
        ldx     #>GMBOX
        jsr     b59_copy_in
        sta     MBOX+11         ; record the mailbox copy result
        jsr     dispatch
        lda     #<MBOX          ; mailbox out
        sta     ZR4
        lda     #>MBOX
        sta     ZR5
        lda     #16
        sta     ZR6
        stz     ZR7
        lda     #<GMBOX
        ldx     #>GMBOX
        jsr     b59_copy_out
        .set    i, 0                ; restore $00-$1F, unrolled
        .rept   32
        lda     ZPSAVE+i
        sta     i
        .set    i, i+1
        .endr
        rts

dispatch:
        stz     MBOX+1
        lda     MBOX
        asl     a
        tax
        cpx     #14
        bcs     1f
        jmp     (optab,x)
1:      lda     #0xee           ; unknown op
        sta     MBOX+1
        rts
op_ping:
        lda     #0x5a
        sta     MBOX+1
        rts
op_bad: lda     #0xee
        sta     MBOX+1
        rts

; copy_in(BUF <- a, len)
cin_a:  lda     #<BUF
        sta     ZR4
        lda     #>BUF
        sta     ZR5
        lda     MBOX+6
        sta     ZR6
        lda     MBOX+7
        sta     ZR7
        lda     MBOX+2
        ldx     MBOX+3
        jmp     b59_copy_in
; copy_out(b <- BUF, len)
cout_b: lda     #<BUF
        sta     ZR4
        lda     #>BUF
        sta     ZR5
        lda     MBOX+6
        sta     ZR6
        lda     MBOX+7
        sta     ZR7
        lda     MBOX+4
        ldx     MBOX+5
        jmp     b59_copy_out
st1:    ora     MBOX+1          ; accumulate a non-zero result as a bit
        sta     MBOX+1
        rts

op_copyr:
        jsr     cin_a
        jsr     st1
        jsr     cout_b
        asl     a
        jmp     st1

op_copyx:
        jsr     cin_a
        jsr     st1
        lda     #<BUF           ; invert len bytes in Bank 59
        sta     ZR20
        lda     #>BUF
        sta     ZR21
        ldx     MBOX+7
        ldy     #0
1:      cpx     #0
        bne     2f
        cpy     MBOX+6
        beq     4f
2:      lda     (ZR20),y
        eor     #0xff
        sta     (ZR20),y
        iny
        bne     3f
        inc     ZR21
        dex
        bra     1b
3:      cpx     #0
        bne     1b
        cpy     MBOX+6
        bne     2b
4:      jsr     cout_b
        asl     a
        jmp     st1

op_spread:
        lda     #<BUF
        sta     ZR6
        lda     #>BUF
        sta     ZR7
        lda     MBOX+10
        sta     ZR4
        stz     ZR5
        lda     MBOX+8
        ldx     MBOX+9
        jsr     b59_read_blk512
        jsr     st1
        lda     #0
        sta     MBOX+6
        lda     #2
        sta     MBOX+7
        jsr     cout_b
        asl     a
        jmp     st1

op_spwrt:
        lda     #0
        sta     MBOX+6
        lda     #2
        sta     MBOX+7
        jsr     cin_a
        jsr     st1
        lda     #<BUF
        sta     ZR6
        lda     #>BUF
        sta     ZR7
        lda     MBOX+10
        sta     ZR4
        stz     ZR5
        lda     MBOX+8
        ldx     MBOX+9
        jsr     b59_write_blk512
        asl     a
        jmp     st1

; ---- fault cases: table of (kind, guest lo/hi, b59 lo/hi, len lo/hi, want)
; kind 0 = copy_in, 1 = copy_out, 2 = read_blk512 (guest = blk lo/mid,
; b59 = buffer, len lo = blk hi, len hi = blk top byte)
op_faults:
        stz     ZR20            ; table index
1:      ldx     ZR20
        lda     ftab,x
        cmp     #0xff
        beq     9f
        lda     ftab+3,x
        sta     ZR4
        lda     ftab+4,x
        sta     ZR5
        lda     ftab+5,x
        sta     ZR6
        lda     ftab+6,x
        sta     ZR7
        lda     ftab,x
        cmp     #2
        beq     3f
        cmp     #1
        beq     2f
        lda     ftab+1,x
        pha
        lda     ftab+2,x
        tax
        pla
        jsr     b59_copy_in
        bra     5f
2:      lda     ftab+1,x
        pha
        lda     ftab+2,x
        tax
        pla
        jsr     b59_copy_out
        bra     5f
3:      lda     ZR4             ; read: buf = b59 field, blk hi = len lo
        sta     ZR6             ; field, top byte = len hi field
        lda     ZR5
        sta     ZR7
        ldx     ZR20
        lda     ftab+5,x
        sta     ZR4
        lda     ftab+6,x
        sta     ZR5
        lda     ftab+1,x
        pha
        lda     ftab+2,x
        tax
        pla
        jsr     b59_read_blk512
5:      ldx     ZR20
        cmp     ftab+7,x
        beq     6f
        inc     MBOX+1
6:      lda     ZR20
        clc
        adc     #8
        sta     ZR20
        bra     1b
9:      rts

        .section .rodata,"a",@progbits
optab:  .word op_bad, op_copyx, op_spread, op_spwrt, op_faults, op_ping, op_copyr
ftab:   ; kind, guest(lo,hi), b59(lo,hi), len(lo,hi), want
        .byte 0, 0x00, 0x01, 0x00, 0x40, 16, 0, 1    ; guest $0100
        .byte 0, 0xf8, 0xbf, 0x00, 0x40, 16, 0, 1    ; guest end $C008
        .byte 0, 0x00, 0xbf, 0x00, 0x40, 0xff, 0xff, 1 ; wrap
        .byte 0, 0x00, 0x40, 0x00, 0x01, 16, 0, 1    ; b59 $0100
        .byte 1, 0x00, 0xc0, 0x00, 0x40, 1, 0, 1     ; copy_out to $C000
        .byte 1, 0x00, 0x40, 0xff, 0xbf, 2, 0, 1     ; b59 src $BFFF+2
        .byte 0, 0x00, 0x01, 0x00, 0x40, 0, 0, 0     ; len 0 -> ok
        .byte 2, 0x23, 0x01, 0x00, 0x40, 0x00, 0x01, 1 ; block >= 2^24
        .byte 2, 0x23, 0x01, 0x00, 0xbf, 0x00, 0x00, 1 ; buf $BF00 + 512
        .byte 0xff
