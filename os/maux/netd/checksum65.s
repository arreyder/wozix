; 65C02 LLVM-MOS ABI. Pointer rc2:rc3, length A:X for IP, rc4:rc5 for FCS.
; Integer return A:X. Scratch rc6..rc9; no shared storage or IRQ changes.
; One section per function, so --gc-sections drops what a daemon never calls.
.section .text.ppp_fcs16,"ax",@progbits
.globl ppp_fcs16
; Reflected CCITT byte fold (poly $8408), tableless. With d = fcs_lo ^ byte,
; d ^= d << 4; the new fcs is lo = fcs_hi ^ (d >> 4) ^ (d << 3) and
; hi = d ^ (d >> 5). rc8 ($08) holds d.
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
    sta $08
    asl
    asl
    asl
    asl
    eor $08
    sta $08
    lsr
    lsr
    lsr
    lsr
    eor $07
    sta $06
    lda $08
    asl
    asl
    asl
    eor $06
    sta $06
    lda $08
    lsr
    lsr
    lsr
    lsr
    lsr
    eor $08
    sta $07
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

.section .text.ip_checksum,"ax",@progbits
.globl ip_checksum
; Sum big-endian words with end-around carry. rc4:rc5 holds the word
; count, rc9 remembers an odd final byte, Y advances through each page.
ip_checksum:
    sta $04
    stx $05
    stz $06
    stz $07
    ldy #0
    txa
    bmi .Lidone
    lsr $05
    ror $04
    lda #0
    rol
    sta $09
.Licheck:
    lda $04
    ora $05
    beq .Liodd
    lda ($02),y
    sta $08
    iny
    bne .Lihigh
    inc $03
.Lihigh:
    lda ($02),y
    iny
    bne .Lilow
    inc $03
.Lilow:
    clc
    adc $06
    sta $06
    lda $08
    adc $07
    sta $07
    bcc .Lilen
    inc $06
    bne .Lilen
    inc $07
.Lilen:
    lda $04
    bne .Lidec
    dec $05
.Lidec:
    dec $04
    bra .Licheck
.Liodd:
    lda $09
    beq .Lidone
    lda ($02),y
    clc
    adc $07
    sta $07
    bcc .Lidone
    inc $06
    bne .Lidone
    inc $07
.Lidone:
    lda $07
    eor #$ff
    tax
    lda $06
    eor #$ff
    rts

.section .text.slip_crc16,"ax",@progbits
.globl slip_crc16
; uint16_t slip_crc16(const unsigned char *p, int len): CCITT-FALSE, MSB
; first. With x = hi ^ byte, x ^= x >> 4, the new crc is
; hi = lo ^ (x >> 3) ^ (x << 4) and lo = x ^ (x << 5). Uses rc2..rc9.
slip_crc16:
    sta $04
    stx $05
    ldy #$ff
    sty $06
    sty $07
    txa
    bmi .Lsdone
    ora $04
    beq .Lsdone
    ldy #0
    lda $04
    beq .Lsbyte
    inc $05
.Lsbyte:
    lda ($02),y
    eor $07
    sta $08          ; x = hi ^ byte
    lsr
    lsr
    lsr
    lsr
    eor $08
    sta $08          ; x ^= x >> 4
    lsr
    lsr
    lsr
    eor $06
    sta $07          ; hi = lo ^ (x >> 3) ...
    lda $08
    asl
    asl
    asl
    asl
    sta $09          ; x << 4
    eor $07
    sta $07          ; ... ^ (x << 4)
    lda $09
    asl
    eor $08
    sta $06          ; lo = x ^ (x << 5)
    iny
    bne .Lscount
    inc $03
.Lscount:
    dec $04
    bne .Lsbyte
    dec $05
    bne .Lsbyte
.Lsdone:
    lda $06
    ldx $07
    rts
