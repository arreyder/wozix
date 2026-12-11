; sp.S -- A2-879 test fixture: a SmartPort card in slot 7 for the sim.c
; harness. The harness does the I/O when $C0F2 is written (parameter list
; address); this ROM only does the firmware's calling convention, and
; tramples $20-$4F and $60-$9F as a real one might.
        .section .rom,"ax",@progbits
        .byte   $A2, $20, $A2, $00, $A2, $03, $A2, $00  ; the signature
        .zero   $18
        .byte   $38, $60, $EA   ; $Cn20 block driver, unused
        .globl  smartport
smartport:                      ; $Cn23
        jmp     serve
        .org    $FF
        .byte   $20             ; $CnFF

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
        sta     $C0F0
        iny
        lda     ($3A),y         ; parameter list
        sta     $C0F1
        iny
        lda     ($3A),y
        sta     $C0F2           ; runs the command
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
        lda     $C0F3
        cmp     #1              ; carry = failed
        rts
