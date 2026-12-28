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

; b1_bulk_setup: A = full pages, Y = low count, X = 0/2 index of the
; source pointer at K_CPY_PROC (K_CPY_MAIN is K_CPY_PROC+2).
; OUT: C=1 for a zero count; else C=0 and X = the destination index.
; CLOBBERS: A, Y.
b1_bulk_setup:
        sta     b1b_pages
        tya
        bne     @nz
        dec     b1b_pages
        bmi     @empty
@nz:    eor     #$FF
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
@empty: sec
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

b1b_pages: .byte 0
b1b_first: .byte 0
b1b_x0:    .byte 0
b1b_tmp:   .byte 0
b1b_src:   .word 0
b1b_dst:   .word 0
