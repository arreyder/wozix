; Handwritten 65C02 versions of the benchmark kernels (ca65 syntax).
; Semantics match apps/bench/kernels.c exactly; main.c fails the run if
; any asm checksum differs from its C counterpart.
;
; ABI: cc65 fastcall, no arguments, uint16_t result in A (lo) / X (hi).
; Scratch: cc65's caller-clobbered zero page (ptr1-3, tmp1-3, sreg,
; regsave). No runtime calls, so nothing here relies on cc65 internals
; beyond zeropage.inc.

        .setcpu "65SC02"   ; base CMOS: no Rockwell bit ops, no WAI/STP (NCR/GTE enhancement-kit 65C02s lack them)
        .include "zeropage.inc"

        .import _bench_src, _bench_dst, _bench_str, _bench_seed
        .export _k_copy_asm, _k_sieve_asm, _k_str_asm, _k_arith_asm

SIEVE_N = 512

; ---------------------------------------------------------------------
; k_copy: src[i] = 7i+3; copy 1 KiB src->dst; sum16(dst)
.proc _k_copy_asm
        lda #<_bench_src        ; fill
        sta ptr1
        lda #>_bench_src
        sta ptr1+1
        ldx #4
        ldy #0
        lda #3
fill:   sta (ptr1),y
        clc
        adc #7
        iny
        bne fill
        inc ptr1+1
        dex
        bne fill

        lda #<_bench_src        ; copy, 4 pages
        sta ptr1
        lda #>_bench_src
        sta ptr1+1
        lda #<_bench_dst
        sta ptr2
        lda #>_bench_dst
        sta ptr2+1
        ldx #4
copy:   lda (ptr1),y
        sta (ptr2),y
        iny
        bne copy
        inc ptr1+1
        inc ptr2+1
        dex
        bne copy

        lda #>_bench_dst        ; sum16: s1 in sreg, s2 in ptr3
        sta ptr2+1
        stz sreg
        stz sreg+1
        stz ptr3
        stz ptr3+1
        ldx #4
fl:     lda (ptr2),y
        clc
        adc sreg
        sta sreg
        bcc :+
        inc sreg+1
:       clc
        lda ptr3
        adc sreg
        sta ptr3
        lda ptr3+1
        adc sreg+1
        sta ptr3+1
        iny
        bne fl
        inc ptr2+1
        dex
        bne fl
        lda sreg+1              ; return s1 ^ s2
        eor ptr3+1
        tax
        lda sreg
        eor ptr3
        rts
.endproc

; ---------------------------------------------------------------------
; k_sieve: flags in dst[0..511]; return number of primes below 512
.proc _k_sieve_asm
        lda #<_bench_dst        ; flags = 1
        sta ptr1
        lda #>_bench_dst
        sta ptr1+1
        ldx #>SIEVE_N
        ldy #0
        lda #1
f1:     sta (ptr1),y
        iny
        bne f1
        inc ptr1+1
        dex
        bne f1
        stz _bench_dst
        stz _bench_dst+1

        lda #<(_bench_dst+SIEVE_N)  ; ptr3 = end
        sta ptr3
        lda #>(_bench_dst+SIEVE_N)
        sta ptr3+1
        lda #2                  ; i = 2, sq = i*i = 4
        sta tmp1
        lda #4
        sta ptr2
        stz ptr2+1

outer:  lda ptr2+1              ; while sq < 512
        cmp #>SIEVE_N
        bcs count
        ldx tmp1
        lda _bench_dst,x
        beq next
        clc                     ; ptr1 = dst + sq
        lda #<_bench_dst
        adc ptr2
        sta ptr1
        lda #>_bench_dst
        adc ptr2+1
        sta ptr1+1
inner:  lda ptr1+1              ; while ptr1 < end
        cmp ptr3+1
        bcc clr
        bne next
        lda ptr1
        cmp ptr3
        bcs next
clr:    lda #0
        sta (ptr1)              ; 65C02 (zp) addressing
        lda ptr1
        clc
        adc tmp1
        sta ptr1
        bcc inner
        inc ptr1+1
        bra inner
next:   lda tmp1                ; sq += 2i + 1
        asl a
        sec
        adc ptr2
        sta ptr2
        bcc :+
        inc ptr2+1
:       inc tmp1
        bra outer

count:  lda #<_bench_dst
        sta ptr1
        lda #>_bench_dst
        sta ptr1+1
        stz sreg
        stz sreg+1
        ldx #>SIEVE_N
        ldy #0
cl:     lda (ptr1),y
        beq skip
        inc sreg
        bne skip
        inc sreg+1
skip:   iny
        bne cl
        inc ptr1+1
        dex
        bne cl
        lda sreg
        ldx sreg+1
        rts
.endproc

; ---------------------------------------------------------------------
; k_str: strcpy, reverse, toggle letter case, len + sum((i+1)*s[i])
; The weighted sum uses a running suffix sum: walking i from len-1 down,
; run += s[i]; total += run  ==>  total = sum((i+1) * s[i]).
.proc _k_str_asm
        ldy #0                  ; strcpy, Y = len
cp:     lda _bench_str,y
        sta _bench_dst,y
        beq cpd
        iny
        bra cp
cpd:    sty tmp1

        dey                     ; reverse: X = i, Y = j
        ldx #0
rv:     stx tmp2
        cpy tmp2
        beq rvd
        bcc rvd
        lda _bench_dst,x
        pha
        lda _bench_dst,y
        sta _bench_dst,x
        pla
        sta _bench_dst,y
        inx
        dey
        bra rv
rvd:
        ldx #0                  ; toggle case of ASCII letters
tg:     cpx tmp1
        beq tgd
        lda _bench_dst,x
        ora #$20
        cmp #$61                ; 'a'
        bcc tn
        cmp #$7B                ; 'z'+1
        bcs tn
        lda _bench_dst,x
        eor #$20
        sta _bench_dst,x
tn:     inx
        bra tg
tgd:
        stz ptr1                ; run = 0
        stz ptr1+1
        lda tmp1                ; total = len
        sta ptr2
        stz ptr2+1
        ldx tmp1
        beq done
sm:     dex
        lda _bench_dst,x
        clc
        adc ptr1
        sta ptr1
        bcc :+
        inc ptr1+1
:       clc
        lda ptr2
        adc ptr1
        sta ptr2
        lda ptr2+1
        adc ptr1+1
        sta ptr2+1
        cpx #0
        bne sm
done:   lda ptr2
        ldx ptr2+1
        rts
.endproc

; ---------------------------------------------------------------------
; k_arith: x=bench_seed (1), acc=0; for i in 1..64:
;   d = 3i+1; x = x*25173 + 13849; acc = (acc + x/d) ^ (x%d)
; d <= 193 fits in 8 bits, so division is 16/8 with a 9-bit remainder.
MUL_K = 25173
ADD_K = 13849

.proc _k_arith_asm
        lda _bench_seed         ; regsave+0/1 = x = seed, +2/3 = acc
        sta regsave
        lda _bench_seed+1
        sta regsave+1
        stz regsave+2
        stz regsave+3
        lda #1                  ; tmp2 = i
        sta tmp2

loop:   lda tmp2                ; d = 3i + 1 -> tmp1
        asl a
        clc
        adc tmp2
        inc a
        sta tmp1

        lda regsave             ; ptr2 = x * MUL_K (low 16 bits)
        sta ptr1
        lda regsave+1
        sta ptr1+1
        lda #<MUL_K
        sta sreg
        lda #>MUL_K
        sta sreg+1
        stz ptr2
        stz ptr2+1
        ldx #16
ml:     lsr sreg+1
        ror sreg
        bcc :+
        clc
        lda ptr2
        adc ptr1
        sta ptr2
        lda ptr2+1
        adc ptr1+1
        sta ptr2+1
:       asl ptr1
        rol ptr1+1
        dex
        bne ml

        clc                     ; x = ptr2 + ADD_K
        lda ptr2
        adc #<ADD_K
        sta regsave
        sta ptr1
        lda ptr2+1
        adc #>ADD_K
        sta regsave+1
        sta ptr1+1

        lda #0                  ; ptr1 = x / d, A = x % d
        ldx #16
dl:     asl ptr1
        rol ptr1+1
        rol a
        bcs sub                 ; 9th bit set: certainly >= d
        cmp tmp1
        bcc nos
sub:    sbc tmp1                ; carry is set on both paths
        inc ptr1                ; quotient bit
nos:    dex
        bne dl
        sta tmp3

        clc                     ; acc = (acc + q) ^ r
        lda regsave+2
        adc ptr1
        sta regsave+2
        lda regsave+3
        adc ptr1+1
        sta regsave+3
        lda regsave+2
        eor tmp3
        sta regsave+2

        inc tmp2
        lda tmp2
        cmp #65
        bne loop
        lda regsave+2
        ldx regsave+3
        rts
.endproc
