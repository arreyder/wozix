; bank1_bulk.inc -- A2-4063: the bulk copy engine's hot loop (bulkio.s
; `copy`), unrolled x4 and relocated from the full $E100 page into the
; bank 1 island. bulkio.s selects LC bank 1 RAM (read + write) with I=1,
; calls b1_bulk_setup, maps the RAMRD/RAMWRT window itself and calls
; b1_bulk_loop with IRQs enabled. Neither routine touches a softswitch or
; zero page beyond reading K_CPY_PROC/K_CPY_MAIN; an IRQ inside the loop is
; bank-transparent (the direct IRQ path never selects an LC bank) and
; writes to the self-modified operands go to Main LC (ALTZP main).
;
; Same windowing as the A2-1003 engine: X starts at -low (mod 256) and
; wraps exactly at the end of the first piece and of each full page; the
; four steps read base+0..3,X and X advances by 4. A Duff entry at step
; (first & 3) with X = first & $FC keeps the wrap on a multiple of four.

; A2-4066: a single short piece (no full page, low < B1B_SMALL) skips the
; x4 operand patching and runs the A2-1003 byte loop (b1b_sm): the x4 setup
; costs more than the unroll saves below about 146 bytes (a2emu65, A2-4066).
B1B_SMALL = 146

; b1_bulk_setup: A = full pages, Y = low count, X = 0/2 index of the
; source pointer at K_CPY_PROC (K_CPY_MAIN is K_CPY_PROC+2).
; OUT: C=1 for a zero count; else C=0 and X = the destination index.
; CLOBBERS: A, Y.
b1_bulk_setup:
        sta     b1b_pages
        tya
        bne     @nz
        dec     b1b_pages
        bpl     @nz
        sec                            ; zero count
        rts
@nz:    lda     b1b_pages
        bne     @big                   ; Y=0 with one page arrives here as 0
        cpy     #B1B_SMALL
        bcs     @big
        tya
        eor     #$FF
        inc
        sta     b1b_x0                 ; X starts at -low, wraps at the end
        lda     K_CPY_PROC,x
        sec
        sbc     b1b_x0
        sta     b1b_sm+1
        lda     K_CPY_PROC+1,x
        sbc     #0
        sta     b1b_sm+2
        txa
        eor     #2
        tax
        lda     K_CPY_PROC,x
        sec
        sbc     b1b_x0
        sta     b1b_sm+4
        lda     K_CPY_PROC+1,x
        sbc     #0
        sta     b1b_sm+5
        lda     #b1b_sm-b1b_s0
        sta     b1b_bra+1
        clc
        rts
@big:   tya
        eor     #$FF
        inc
        sta     b1b_first              ; -low mod 256 (0 for a full page)
        and     #$FC
        sta     b1b_x0
        lda     b1b_first
        and     #3
        sta     b1b_tmp
        asl
        adc     b1b_tmp                ; 3 * step (C=0 after asl of <= 3)
        asl
        sta     b1b_bra+1              ; 6 bytes per step
        lda     K_CPY_PROC,x
        sec
        sbc     b1b_first
        sta     b1b_src
        lda     K_CPY_PROC+1,x
        sbc     #0
        sta     b1b_src+1
        txa
        eor     #2
        tax
        lda     K_CPY_PROC,x
        sec
        sbc     b1b_first
        sta     b1b_dst
        lda     K_CPY_PROC+1,x
        sbc     #0
        sta     b1b_dst+1
        ldy     #0
@pat:   lda     b1b_src
        sta     b1b_s0+1,y
        lda     b1b_src+1
        sta     b1b_s0+2,y
        lda     b1b_dst
        sta     b1b_s0+4,y
        lda     b1b_dst+1
        sta     b1b_s0+5,y
        inc     b1b_src
        bne     :+
        inc     b1b_src+1
:       inc     b1b_dst
        bne     :+
        inc     b1b_dst+1
:       tya
        clc
        adc     #6
        tay
        cpy     #24
        bne     @pat
        clc
        rts

; b1_bulk_loop: copy the window b1_bulk_setup prepared. CLOBBERS: A, X.
b1_bulk_loop:
        ldx     b1b_x0
b1b_bra:
        bra     b1b_s0                 ; operand = 6 * entry step
b1b_s0: lda     $FFFF,x
        sta     $FFFF,x
        lda     $FFFF,x
        sta     $FFFF,x
        lda     $FFFF,x
        sta     $FFFF,x
        lda     $FFFF,x
        sta     $FFFF,x
        inx
        inx
        inx
        inx
        bne     b1b_s0
        dec     b1b_pages
        bmi     @done
        inc     b1b_s0+2
        inc     b1b_s0+5
        inc     b1b_s0+8
        inc     b1b_s0+11
        inc     b1b_s0+14
        inc     b1b_s0+17
        inc     b1b_s0+20
        inc     b1b_s0+23
        bra     b1b_s0
@done:  rts
b1b_sm: lda     $FFFF,x                ; short piece: one window, no page
        sta     $FFFF,x
        inx
        bne     b1b_sm
        rts

b1b_pages: .byte 0
b1b_first: .byte 0
b1b_x0:    .byte 0
b1b_tmp:   .byte 0
b1b_src:   .word 0
b1b_dst:   .word 0

; A2-4153: b1_file_copy -- the former bulkio.s file_copy body, moved
; here to free $E100-page room for the short-copy fast path. Called
; from the file_copy stub with LC bank 1 selected and the entry
; $C011 byte pushed; returns through BULK_COPY (bulkio.s `copy:`),
; then restores the $C000 RAMWRT state and the entry LC bank.
BULK_COPY  = $E16C          ; bulkio.s `copy:` (bulkio.inc, asserted there)
BULK_OUT   = $E1E7          ; bulkio.s @out tail: restores the LC bank
b1_file_copy:
        pla
        sta     $E0FB
        lda     K_CURBANK
        sta     $E0F8               ; BULK_BANK
        sta     $C073
        lda     K_PRC_USER_PTR
        sta     K_CPY_PROC
        lda     K_PRC_USER_PTR+1
        sta     K_CPY_PROC+1
        lda     #<K_PMLI_XFER_BUF
        sta     K_CPY_MAIN
        lda     #>K_PMLI_XFER_BUF
        sta     K_CPY_MAIN+1
        lda     $C018
        pha
        sta     $C000
        jsr     BULK_COPY
        pla
        bpl     :+
        sta     $C001
:       clc
        lda     $E0FB
        pha
        jmp     BULK_OUT
