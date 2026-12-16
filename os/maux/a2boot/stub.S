; stub.S -- a stand-in kernel for Phase A (A2-878): shows that it was loaded
; and entered, in whichever column mode a2boot left, and stops. Built twice,
; for /boot/maux and /boot/maux.old.
;
; The image has a main segment (this code, padded so that the file needs an
; indirect block) and one in aux bank 1, filled by the image builder.

BOOTINFO   = $0300
BI_COLS    = BOOTINFO+19
RAMWRTOFF  = $C004
RAMWRTON   = $C005
ROW        = $06D0              ; row 21 of text page 1

        .section .stub,"ax",@progbits
        .globl  stub_entry
stub_entry:
        ldx     #0              ; characters written
        ldy     #0              ; cell offset in the row
put:    lda     text,x
        beq     done
        ora     #$80
        pha
        lda     BI_COLS
        cmp     #80
        bne     main_cell
        ; 80 columns: even characters in aux, odd in main, same offset
        txa
        and     #1
        bne     odd
        pla
        sta     RAMWRTON
        sta     ROW,y
        sta     RAMWRTOFF
        jmp     next
odd:    pla
        sta     ROW,y
        iny
        jmp     next
main_cell:
        pla
        sta     ROW,y
        iny
next:   inx
        bne     put
done:
        jmp     stub_halt

text:
#ifdef OLD
        .asciz  "MAUX STUB (old) RUNNING"
#elif defined(WOZ128)
        .asciz  "WOZ128 STUB RUNNING"
#else
        .asciz  "MAUX STUB RUNNING"
#endif

; Above anything a2boot occupies, so that a test can tell "the stub is
; running" from "a2boot passed this address".
        .section .halt,"ax",@progbits
        .globl  stub_halt
stub_halt:
        jmp     stub_halt
