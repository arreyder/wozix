.section .text.maux__crc16,"ax",@progbits
.globl maux__crc16
; unsigned maux__crc16(const unsigned char *p, unsigned char n): the LLVM-MOS
; form of crc16() in sdk/maux/common/net.c (cc65 keeps the C). Same byte step
; as slip_crc16 in os/maux/netd/checksum65.s. Uses rc2..rc9.
maux__crc16:
    tax
    ldy #$ff
    sty $06
    sty $07
    iny
    cpx #0
    beq .Lndone
.Lnbyte:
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
    dex
    bne .Lnbyte
.Lndone:
    lda $06
    ldx $07
    rts
