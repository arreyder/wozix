; fakesp.S -- A2-878 test fixture: a SmartPort "card" in slot 7 for a2emu65,
; which has no disk. Sector n of the volume is preloaded in aux bank
; 2 + n/64 at $4000 + (n%64)*512. It tramples $20-$4F and $60-$9F as a
; firmware might, so a caller that relies on them is caught.

        .section .rom,"ax",@progbits
        ; $Cn00: ldx #$20, ldx #$00, ldx #$03, ldx #$00 -- the signature
        .byte   $A2, $20, $A2, $00, $A2, $03, $A2, $00
        .zero   $18
        ; $Cn20 block driver (unused here), $Cn23 SmartPort dispatch
        .byte   $38, $60, $EA
        .globl  smartport
smartport:
        jmp     serve           ; the caller's frame is untouched
        .org    $FF
        .byte   $20             ; $CnFF: the block driver's offset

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
        cmp     #1
        bne     bad
        iny
        lda     ($3A),y         ; parameter list
        sta     $3C
        iny
        lda     ($3A),y
        sta     $3D
        ldy     #1
        lda     ($3C),y         ; unit
        cmp     #1
        bne     bad
        ldy     #2
        lda     ($3C),y         ; buffer
        sta     $3E
        iny
        lda     ($3C),y
        sta     $3F
        iny
        lda     ($3C),y         ; block low
        sta     $40
        iny
        lda     ($3C),y
        sta     $41
        ; bank = 2 + block / 64, page = $40 + (block % 64) * 2
        lda     $40
        and     #$3F
        asl     a
        clc
        adc     #$40
        sta     $43
        lda     #0
        sta     $42
        lda     $40
        asl     a
        rol     $41
        asl     a
        rol     $41             ; $41 = block / 64
        lda     $41
        clc
        adc     #2
        sta     $C073
        sta     $C003           ; this code is in $Cn: RAMRD does not move it
        ldy     #0
        ldx     #2
copy:   lda     ($42),y
        sta     ($3E),y
        iny
        bne     copy
        inc     $43
        inc     $3F
        dex
        bne     copy
        sta     $C002
        lda     #0
        sta     $C073
        ldx     #$2F
trash1: lda     #$EE
        sta     $20,x
        dex
        bpl     trash1
        ldx     #$3F
trash2: sta     $60,x
        dex
        bpl     trash2
        lda     #0
        clc
        rts
bad:    lda     #$27
        sec
        rts
