; sp.S -- A2-879 test fixture: a SmartPort card for the sim.c harness. The harness does the
; I/O when the card's third register ($C082 + 16 * slot) is written (parameter list
; address); this ROM only does the firmware's calling convention, and tramples $20-$4F
; and $60-$9F as a real one might.
;
; A2-934: any slot (-DSLOT=n, default 7: the card's ROM is at $Cn00, its I/O at
; $C080 + 16 * n; scripts/build-sp-card.sh builds it), and, with -DSOFTSP, the layout of the
; A2Pico softSP on the bench: the signature $20 $00 $03 $00, the block entry at $Cn0A and
; the SmartPort dispatch at $Cn0D ($CnFF = $0A), and "6ASoftSP" in the page's tail.
;
; A2-944: with -DBOOT the card has a boot ROM, as a real one does: entered at $Cn00 (the
; signature is harmless code), it branches to $Cn40, reads block 0 of unit 1 to $0800 and enters
; it with X = slot * 16, as the firmware boots a card. (scripts/build-sp-card.sh --boot)
#ifndef SLOT
#define SLOT 7
#endif
IO = 0xC080 + SLOT * 16
        .section .rom,"ax",@progbits
        .byte   $A2, $20, $A2, $00, $A2, $03, $A2, $00  ; the signature
#ifdef BOOT
#define BOOTJUMP        bra boot
#else
#define BOOTJUMP        .zero 2
#endif
#ifdef SOFTSP
        BOOTJUMP
        .byte   $38, $60, $EA   ; $Cn0A block driver, unused
        .globl  smartport
smartport:                      ; $Cn0D
        jmp     serve
#ifdef BOOT
        .org    $40
boot:   ldx     #6
bl:     lda     blist,x
        sta     $0200,x
        dex
        bpl     bl
        jsr     smartport
        .byte   1
        .word   $0200
        bcs     bfail
        ldx     #SLOT * 16
        jmp     $0801
bfail:  jmp     bfail
blist:  .byte   3, 1, $00, $08, 0, 0, 0
#endif
        .org    $F0
        .ascii  "6ASoftSP"
        .org    $FF
        .byte   $0A             ; $CnFF
#else
        BOOTJUMP
        .zero   $16
        .byte   $38, $60, $EA   ; $Cn20 block driver, unused
        .globl  smartport
smartport:                      ; $Cn23
        jmp     serve
#ifdef BOOT
        .org    $40
boot:   ldx     #6
bl:     lda     blist,x
        sta     $0200,x
        dex
        bpl     bl
        jsr     smartport
        .byte   1
        .word   $0200
        bcs     bfail
        ldx     #SLOT * 16
        jmp     $0801
bfail:  jmp     bfail
blist:  .byte   3, 1, $00, $08, 0, 0, 0
#endif
        .org    $FF
        .byte   $20             ; $CnFF
#endif

        .section .exp,"ax",@progbits    ; $C800: the cards' shared expansion ROM space
serve:
        pla                     ; the JSR's return address: inline bytes
        sta     $3A
        pla
        sta     $3B
        clc
        lda     $3A
        adc     #3
        tax
        lda     $3B
        adc     #0
        pha
        txa
        pha
        ldy     #1
        lda     ($3A),y         ; command
        sta     IO
        iny
        lda     ($3A),y         ; parameter list
        sta     IO+1
        iny
        lda     ($3A),y
        sta     IO+2            ; runs the command
        ldx     #$2F
trash1: lda     #$EE
        sta     $20,x
        dex
        bpl     trash1
        ldx     #$3F
trash2: sta     $60,x
        dex
        bpl     trash2
        ldx     #0
        ldy     #2
        lda     IO+3
        cmp     #1              ; carry = failed
        rts
