; 65C02 LLVM-MOS ABI. Pointer rc2:rc3, length A:X for IP, rc4:rc5 for FCS.
; Integer return A:X. Scratch rc6..rc9; no shared storage or IRQ changes.
.text
.globl ppp_fcs16
ppp_fcs16:
    sta $06
    stx $07
    lda $05
    bmi .Lfdone
    ora $04
    beq .Lfdone
.Lfbyte:
    lda ($02)
    eor $06
    sta $06
    ldx #8
.Lfbit:
    lsr $07
    ror $06
    bcc .Lfnext
    lda $06
    eor #$08
    sta $06
    lda $07
    eor #$84
    sta $07
.Lfnext:
    dex
    bne .Lfbit
    inc $02
    bne .Lfptr
    inc $03
.Lfptr:
    lda $04
    bne .Lflen
    dec $05
.Lflen:
    dec $04
    lda $04
    ora $05
    bne .Lfbyte
.Lfdone:
    lda $06
    ldx $07
    rts

.globl ip_checksum
ip_checksum:
    cpx #0
    bne .Liref
    cmp #65
    bcs .Liref
    bra .Lifast
.Liref:
    jmp ip_checksum_ref
.Lifast:
    sta $04
    stx $05
    stz $06
    stz $07
    ldy #0
    txa
    bmi .Lidone
    lda $04
    ora $05
    beq .Lidone
.Libyte:
    lda ($02),y
    clc
    adc $07
    sta $07
    bcc .Lihi
    inc $06
    bne .Lihi
    inc $07
.Lihi:
    iny
    bne .Liptr1
    inc $03
.Liptr1:
    lda $04
    bne .Lilen1
    dec $05
.Lilen1:
    dec $04
    lda $04
    ora $05
    beq .Lidone
    lda ($02),y
    clc
    adc $06
    sta $06
    bcc .Lilo
    inc $07
    bne .Lilo
    inc $06
.Lilo:
    iny
    bne .Liptr2
    inc $03
.Liptr2:
    lda $04
    bne .Lilen2
    dec $05
.Lilen2:
    dec $04
    lda $04
    ora $05
    bne .Libyte
.Lidone:
    lda $07
    eor #$ff
    tax
    lda $06
    eor #$ff
    rts
