; b59asm.s -- hot loops of the VFS bank in 65C02 assembly (A2-890).
;
; The compiled C of these took 3-5 times the room and 2-10 times the cycles
; (mx_count_free alone was 521 bytes). Each has a C reference in b59ref.h that
; the host build uses and the mos-sim test (test/asm_test.c) compares against.
;
; llvm-mos C ABI used here: pointers and the integers after the first take
; rc2.. in declaration order (rcN = zero page $N), the first integer takes
; A (low) : X (high); an integer result is in A (8 bit) or A:X (16 bit), a
; pointer result in rc2:rc3. Callee may
; clobber A, X, Y and rc2..rc19; rc0/rc1 and rc20..rc31 are kept. No interrupt
; window is opened or closed here and nothing touches a softswitch.

        .section .text.b59asm,"ax",@progbits

; int mx_count_free(mx_fs_t *fs, uint32_t map_zone0, uint32_t nbits, uint32_t *out)
;   fs rc2:rc3, map_zone0 A:X:rc4:rc5, nbits rc6:rc7:rc8:rc9, out rc10:rc11
;   -> *out = the number of zero bits among bits 1..nbits of the bitmap that
;      starts at zone map_zone0 (bit 0 is reserved and the bits past nbits in
;      the last byte are padding: neither counts), A:X = 0, or -5 (MX_EIO) when
;      a zone cannot be read -- or when map_zone0 or nbits needs more than 16
;      bits (no SmartPort volume does).
;   A gap (mx_irq_gap) is opened before each run of up to 64 bytes. Zone
;   numbers come from mx_cache_get; the loop keeps everything in zero-page
;   cells it first pushes and later pops, and fs and out on the stack.
;   Cells: $14:$15 zone, $16:$17 bytes left, $18:$19 offset in the zone,
;   $1A:$1B pointer, $1C:$1D count, $1E = (nbits & 7), bit 7 while in the
;   first zone.
        .globl  mx_count_free
mx_count_free:
        sta     $0C             ; the zone's low word, until the cells are free
        stx     $0D
        lda     $04
        ora     $05
        ora     $08
        ora     $09
        beq     0f
        jmp     eio0            ; beyond 16 bits
0:
        ldx     #0
1:      lda     $14,x           ; keep the cells we use
        pha
        inx
        cpx     #11
        bne     1b
        lda     $03             ; fs and out, for later
        pha
        lda     $02
        pha
        lda     $0B
        pha
        lda     $0A
        pha
        lda     $0C
        sta     $14
        lda     $0D
        sta     $15
        lda     $06
        and     #7
        ora     #$80
        sta     $1E
        lsr     $07             ; bytes to count = (nbits >> 3) + 1
        ror     $06
        lsr     $07
        ror     $06
        lsr     $07
        ror     $06
        inc     $06
        bne     2f
        inc     $07
2:      lda     $06
        sta     $16
        lda     $07
        sta     $17
        stz     $1C
        stz     $1D
zone:   stz     $18
        stz     $19
        tsx                     ; fs is 3 and 4 bytes up the stack
        inx
        inx
        inx
        lda     $0100,x
        sta     $02
        inx
        lda     $0100,x
        sta     $03
        lda     $14             ; the zone, as a 32-bit number
        ldx     $15
        stz     $04
        stz     $05
        jsr     mx_cache_get    ; a pointer comes back in rc2:rc3
        lda     $02
        sta     $1A
        lda     $03
        sta     $1B
        ora     $1A
        bne     0f
        jmp     eio1
0:
        bit     $1E             ; bit 0 is reserved, and not free: take it off
        bpl     3f              ;   once, from the first byte of the first zone
        lda     ($1A)
        lsr
        bcs     3f
        lda     $1C
        bne     4f
        dec     $1D
4:      dec     $1C
3:      lda     $1E
        and     #$7F
        sta     $1E
chunk:  lda     $19
        cmp     #4
        bcs     nextz           ; the whole zone is done
        jsr     mx_irq_gap
        lda     $16
        ldx     $17
        cmp     #1
        bne     5f
        cpx     #0
        beq     last            ; one byte left: it is the tail
5:      sec                     ; at most 64 bytes, and not the last one
        lda     $16
        sbc     #1
        sta     $0E
        lda     $17
        sbc     #0
        bne     6f
        lda     $0E
        cmp     #65
        bcc     7f
6:      lda     #64
7:      sta     $0C
        ldy     #0
8:      lda     ($1A),y         ; zero bits of the byte: a table for each nibble
        sta     $0D
        and     #$0F
        tax
        lda     ztbl,x
        sta     $0E
        lda     $0D
        lsr
        lsr
        lsr
        lsr
        tax
        lda     ztbl,x
        clc
        adc     $0E
        clc
        adc     $1C
        sta     $1C
        bcc     9f
        inc     $1D
9:      iny
        cpy     $0C
        bne     8b
        clc                     ; the next run
        lda     $1A
        adc     $0C
        sta     $1A
        bcc     10f
        inc     $1B
10:     clc
        lda     $18
        adc     $0C
        sta     $18
        bcc     11f
        inc     $19
11:     sec
        lda     $16
        sbc     $0C
        sta     $16
        bcs     chunk
        dec     $17
        bra     chunk
nextz:  inc     $14
        bne     0f
        inc     $15
0:      jmp     zone
last:   lda     ($1A)           ; the last byte: the bits past nbits are not free
        sta     $0D
        lda     #$FE
        ldx     $1E
        beq     13f
12:     asl
        dex
        bne     12b
13:     ora     $0D
        sta     $0D
        and     #$0F
        tax
        lda     ztbl,x
        sta     $0E
        lda     $0D
        lsr
        lsr
        lsr
        lsr
        tax
        lda     ztbl,x
        clc
        adc     $0E
        clc
        adc     $1C
        sta     $1C
        bcc     14f
        inc     $1D
14:     pla                     ; out
        sta     $02
        pla
        sta     $03
        pla
        pla                     ; fs
        ldy     #0
        lda     $1C
        sta     ($02),y
        iny
        lda     $1D
        sta     ($02),y
        iny
        lda     #0
        sta     ($02),y
        iny
        sta     ($02),y
        jsr     popcells
        lda     #0
        tax
        rts
eio1:   pla
        pla
        pla
        pla
        jsr     popcells
eio0:   lda     #$FB            ; MX_EIO, -5
        ldx     #$FF
        rts

popcells:                       ; the 11 cells back, last first
        pla                     ; the return address of this call
        sta     $0C
        pla
        sta     $0D
        ldx     #10
15:     pla
        sta     $14,x
        dex
        bpl     15b
        lda     $0D             ; and back out through it
        pha
        lda     $0C
        pha
        rts

ztbl:
        .byte   4,3,3,2,3,2,2,1,3,2,2,1,2,1,1,0

; int mx_dirfind(const uint8_t *zone, unsigned first, unsigned end,
;                const uint8_t *name, uint8_t nlen)
;   zone rc2:rc3, first A:X, end rc4:rc5, name rc6:rc7, nlen rc8
;   -> A:X = the offset of the first entry at first, first+32, ... below end
;      that is in use (inode word nonzero) and called name (nlen bytes; the
;      field then holds a NUL, or is all 30 characters), or $FFFF.
;   Offsets and end are multiples of 32 within one 1 KiB zone.
        .globl  mx_dirfind
mx_dirfind:
        sta     $09             ; the offset
        stx     $0A
        lda     $08
        cmp     #31
        bcs     8f              ; a name longer than 30 is nowhere
        clc
        adc     #2
        sta     $0D             ; Y at the end of the name, in the entry
        sec                     ; name - 2: the same Y indexes entry and name
        lda     $06
        sbc     #2
        sta     $06
        lda     $07
        sbc     #0
        sta     $07
1:      lda     $09             ; offset >= end: not found
        cmp     $04
        lda     $0A
        sbc     $05
        bcs     8f
        clc                     ; rc11:rc12 = the entry
        lda     $02
        adc     $09
        sta     $0B
        lda     $03
        adc     $0A
        sta     $0C
        lda     ($0B)           ; the inode word: a free entry has none
        ldy     #1
        ora     ($0B),y
        beq     7f
        ldy     #2
4:      cpy     $0D
        beq     5f
        lda     ($0B),y
        cmp     ($06),y
        bne     7f
        iny
        bra     4b
5:      cpy     #32             ; all 30 characters: no NUL to look for
        beq     6f
        lda     ($0B),y
        bne     7f
6:      lda     $09
        ldx     $0A
        rts
7:      clc                     ; the next entry
        lda     $09
        adc     #32
        sta     $09
        bcc     1b
        inc     $0A
        bra     1b
8:      lda     #$FF
        tax
        rts

; uint8_t mx_namecpy(char *dst, const uint8_t *src)
;   dst rc2:rc3, src rc4:rc5 -> copies src up to its NUL or 30 characters,
;   NUL-terminates dst, A = the length copied.
        .globl  mx_namecpy
mx_namecpy:
        ldy     #0
1:      cpy     #30
        beq     2f
        lda     ($04),y
        beq     2f
        sta     ($02),y
        iny
        bra     1b
2:      lda     #0
        sta     ($02),y
        tya
        rts

; void mx_zero(uint8_t *p, unsigned from, unsigned to)
; p: rc2:rc3, from: A:X, to: rc4:rc5. Keep the 128-byte interrupt gaps
; from minix_ro.c (MX_GAP_BYTES). mx_irq_gap preserves the rc registers.
        .section .text.mx_zero,"ax",@progbits
        .globl  mx_zero
mx_zero:
        sta     $06
        stx     $07
        lda     $04
        sec
        sbc     $06
        sta     $04
        lda     $05
        sbc     $07
        bcc     .Lzero_done
        sta     $05
        ora     $04
        beq     .Lzero_done

        lda     $06
        clc
        adc     $02
        sta     $02
        lda     $07
        adc     $03
        sta     $03
.Lzero_chunk:
        jsr     mx_irq_gap
        ldy     #128
        lda     $05
        bne     .Lzero_full
        lda     $04
        bmi     .Lzero_full
        tay
.Lzero_full:
        sty     $06
        tya
        and     #7
        tax
        lda     #0
        cpx     #0
        beq     .Lzero_groups
.Lzero_tail:
        dey
        sta     ($02),y
        dex
        bne     .Lzero_tail
.Lzero_groups:
        cpy     #0
        beq     .Lzero_advance
.Lzero_group:
        .rept 8
        dey
        sta     ($02),y
        .endr
        cpy     #0
        bne     .Lzero_group
.Lzero_advance:
        lda     $04
        sec
        sbc     $06
        sta     $04
        bcs     .Lzero_left
        dec     $05
.Lzero_left:
        ora     $05
        beq     .Lzero_done
        lda     $02
        clc
        adc     $06
        sta     $02
        bcc     .Lzero_chunk
        inc     $03
        bra     .Lzero_chunk
.Lzero_done:
        rts
