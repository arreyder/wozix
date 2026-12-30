; Bounded RLE / zero-run decoders (NMOS 6502, ca65), apple2-lab original.
; docs/research/compression-6502.md
;
; Token c (one byte), output limit checked BEFORE every run:
;   $00-$7F  c+1 literal bytes follow                         (both formats)
;   $80-$FF  RLE:  c-$7D copies (3..130) of the next byte
;            ZRLE: c-$7F zero bytes (1..128), no value byte
; Decoding stops when dst reaches end. A run that would pass end sets
; dec_status = 1 and writes nothing of that run.
;
; Interface (zero page z_src, z_dst, z_end; returns z_dst = end pointer):
;   zdec_rle / zdec_zrle

        .exportzp z_src, z_dst, z_end
        .export zdec_rle, zdec_zrle, zdec_status

        .zeropage
z_src:  .res 2
z_dst:  .res 2
z_end:  .res 2
z_n:    .res 1

        .bss
zdec_status: .res 1
z_zero: .res 1                  ; nonzero: ZRLE runs (no value byte)

        .code
zdec_zrle:
        lda #1
        .byte $2C               ; BIT abs: skip the next 2-byte instruction
zdec_rle:
        lda #0
        sta z_zero
        lda #0
        sta zdec_status
        ldy #0
@next:  lda z_dst               ; done when dst == end
        cmp z_end
        bne @tok
        lda z_dst+1
        cmp z_end+1
        beq @done
@tok:   lda (z_src),y
        inc z_src
        bne :+
        inc z_src+1
:       tax
        bmi @run
        inx                     ; literals: n = c + 1 (1..128)
        stx z_n
        jsr @room
        bcs @bad
        ldy #0
@lit:   lda (z_src),y
        sta (z_dst),y
        iny
        cpy z_n
        bne @lit
        tya
        clc
        adc z_src
        sta z_src
        bcc :+
        inc z_src+1
:       jmp @adv
@run:   lda z_zero
        bne @zr
        txa
        sec
        sbc #$7D                ; 3..130
        sta z_n
        jsr @room
        bcs @bad
        ldy #0
        lda (z_src),y           ; the repeated byte
        inc z_src
        bne @fill
        inc z_src+1
        jmp @fill
@zr:    txa
        sec
        sbc #$7F                ; 1..128
        sta z_n
        jsr @room
        bcs @bad
        lda #0
@fill:  ldy #0
@f:     sta (z_dst),y
        iny
        cpy z_n
        bne @f
@adv:   lda z_n                 ; dst += n
        clc
        adc z_dst
        sta z_dst
        bcc :+
        inc z_dst+1
:       ldy #0
        jmp @next
@bad:   lda #1
        sta zdec_status
@done:  rts
; C clear if dst + z_n <= end (16-bit), else C set.
@room:  lda z_dst
        clc
        adc z_n
        tax
        lda z_dst+1
        adc #0
        bcs @no                 ; past $FFFF
        cmp z_end+1
        bcc @yes
        bne @no
        cpx z_end
        beq @yes
        bcs @no
@yes:   clc
        rts
@no:    sec
        rts
