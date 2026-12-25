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

; ---------------------------------------------------------------------
; A2-1402: the A2-1391 mount table in 65C02 assembly. The compiled C of
; these was ~885 B; the third VFS zone-cache slot costs 1,024 B of .bss,
; so the helpers pay for it. Field offsets are pinned by asserts in
; pdos.c; b59ref.h keeps the C twins for the host builds, which do not
; define __mos__.
;
; uint8_t mnt_attach(void): invalidate the zone cache, read the
; superblock, copy the geometry, check the magic and rebuild the
; bitmap/inode-table fields. Returns 0 or $27 (E_IO).
        .section .text.b59mnt,"ax",@progbits
        .globl  mnt_attach
mnt_attach:
        stz     pd+50           ; cache[0].valid (MX_CACHE_SLOTS=2)
        stz     pd+1082         ; cache[1].valid
        lda     #<(pd+6)
        sta     $02
        lda     #>(pd+6)
        sta     $03
        lda     #1
        ldx     #0
        stz     $04
        stz     $05
        jsr     mx_cache_get
        lda     $02
        ora     $03
        bne     1f
        lda     #$27
        rts
1:      ldy     #0
        lda     ($02),y
        sta     pd+12
        iny
        lda     ($02),y
        sta     pd+13
        ldy     #4
        lda     ($02),y
        sta     pd+14
        iny
        lda     ($02),y
        sta     pd+15
        ldy     #6
        lda     ($02),y
        sta     pd+16
        iny
        lda     ($02),y
        sta     pd+17
        ldy     #8
        lda     ($02),y
        sta     pd+18
        iny
        lda     ($02),y
        sta     pd+19
        ldy     #16
        lda     ($02),y
        sta     pd+22
        iny
        lda     ($02),y
        sta     pd+23
        ldy     #18
        lda     ($02),y
        sta     pd+24
        iny
        lda     ($02),y
        sta     pd+25
        ldy     #20
        lda     ($02),y
        sta     pd+26
        iny
        lda     ($02),y
        sta     pd+27
        iny
        lda     ($02),y
        sta     pd+28
        iny
        lda     ($02),y
        sta     pd+29
        lda     pd+22
        cmp     #$78
        bne     9f
        lda     pd+23
        cmp     #$24
        bne     9f
        lda     #<pd+38
        sta     $08
        lda     #>pd+38
        sta     $09
        lda     pd+14
        sta     $06
        lda     pd+15
        sta     $07
        jsr     .Lsh13
        lda     #<pd+42
        sta     $08
        lda     #>pd+42
        sta     $09
        lda     pd+16
        sta     $06
        lda     pd+17
        sta     $07
        jsr     .Lsh13
        lda     pd+14
        clc
        adc     pd+16
        adc     #2              ; 2 + imap + zmap (low half)
        sta     pd+34
        lda     pd+15
        adc     pd+17
        sta     pd+35
        lda     #0
        adc     #0
        sta     pd+36
        lda     #0
        adc     #0
        sta     pd+37
        lda     #0
        rts
9:      lda     #$27
        rts
; $06/$07 << 13 into the 4 bytes at $08/$09 (the imap/zmap bit counts)
.Lsh13:
        lda     $06
        and     #7
        asl
        asl
        asl
        asl
        asl
        ldy     #1
        sta     ($08),y
        lda     #0
        ldy     #0
        sta     ($08),y
        lda     $06
        lsr
        lsr
        lsr
        sta     $0E
        lda     $07
        asl
        asl
        asl
        asl
        asl
        ora     $0E
        ldy     #2
        sta     ($08),y
        lda     $07
        lsr
        lsr
        lsr
        ldy     #3
        sta     ($08),y
        rts

; uint8_t mnt_use(uint8_t idx) -- A = table slot. Flush the current
; volume, publish the unit for the page-1 upcall, attach the new one.
        .globl  mnt_use
mnt_use:
        pha
        tax
        lda     pd+1,x
        cpx     pd+0
        bne     1f
        pla
        lda     #0
        rts
1:      lda     #<(pd+6)
        sta     $02
        lda     #>(pd+6)
        sta     $03
        jsr     mx_flush
        sta     $0F
        txa
        ora     $0F
        beq     2f
        pla
        lda     #$27
        rts
2:      pla
        pha
        clc
        adc     #<(pd+1)
        sta     $04
        lda     #>(pd+1)
        adc     #0
        sta     $05
        stz     $02
        stz     $03
        lda     #1
        sta     $06
        stz     $07
        lda     #$fc
        ldx     #$12
        jsr     b59_copy_out
        jsr     mnt_attach
        cmp     #0
        beq     3f
        sta     $0F
        pla
        lda     #$ff
        sta     pd+0
        lda     $0F
        rts
3:      pla
        sta     pd+0
        jsr     drop_lookup
        lda     #0
        rts

; uint8_t path_enter(char *p) -- p in $02/$03. Route an absolute path to
; its fixed mount point (/, /mnt, /home) and make it fs-relative.
        .globl  path_enter
path_enter:
        lda     $02
        pha
        lda     $03
        pha
        ldy     #0
        lda     ($02),y
        cmp     #$2f
        beq     1f
        pla
        pla
        lda     #$46
        rts
1:      ldy     #1
        lda     ($02),y
        cmp     #$6d
        beq     2f
        cmp     #$68
        bne     8f
        ldy     #2
        lda     ($02),y
        cmp     #$6f
        bne     8f
        ldy     #3
        lda     ($02),y
        cmp     #$6d
        bne     8f
        ldy     #4
        lda     ($02),y
        cmp     #$65
        bne     8f
        ldy     #5
        lda     ($02),y
        beq     7f
        cmp     #$2f
        beq     7f
        bra     8f
2:      ldy     #2
        lda     ($02),y
        cmp     #$6e
        bne     8f
        ldy     #3
        lda     ($02),y
        cmp     #$74
        bne     8f
        ldy     #4
        lda     ($02),y
        beq     6f
        cmp     #$2f
        beq     6f
        bra     8f
6:      lda     pd+2          ; /mnt mounted? else the root
        beq     8f
        lda     #1
        ldx     #4
        bra     3f
7:      lda     pd+3          ; /home mounted? else the root
        beq     8f
        lda     #2
        ldx     #5
        bra     3f
8:      lda     #0
        ldx     #0
3:      phx                     ; keep the prefix length across mnt_use
        jsr     mnt_use         ; A = table slot
        sta     $0F
        plx
        lda     $0F
        beq     4f
        pla
        pla
        lda     $0F
        rts
4:      pla
        sta     $03
        pla
        sta     $02
        cpx     #0
        beq     5f
        stx     $0E
        ldy     #0
10:     tya
        clc
        adc     $0E
        tay
        lda     ($02),y
        sta     $0F
        tya
        sec
        sbc     $0E
        tay
        lda     $0F
        sta     ($02),y
        beq     11f
        iny
        bne     10b
11:     cpy     #0
        bne     5f
        lda     #$2f
        sta     ($02),y
        iny
        lda     #0
        sta     ($02),y
5:      lda     #0
        rts


; ---------------------------------------------------------------------
; A2-2961: pd_to_prodos(uint32_t t, uint8_t *out): Unix seconds to a
; ProDOS date/time pair (4 bytes, out[0..1] date and out[2..3] time).
; t = A:X:rc2:rc3, out = rc4:rc5.  The compiled C cost 653 B of Bank 59
; (its save frame and 16-bit loops); this keeps rc20..rc31 untouched and
; uses rc2..rc19 only between the division calls.  A2-3624: the two
; __udivsi3 calls (and __mulhi3) became the pd_div86400/pd_div60 helpers
; at the end of this file; pd_div86400 returns the 17-bit remainder in
; $04..$06 so minutes are simply remainder / 60.  test-b59-asm.sh
; compares both helpers and this conversion with the C references on
; mos-sim.
        .section .zp.bss,"aw",@nobits
.Ltp_t:    .zero 4
.Ltp_days: .zero 2

        .section .rodata
.Ltp_blo:
        .byte   0,31,59,90,120,151,181,212,243,17,48,78
.Ltp_bhi:
        .byte   0,0,0,0,0,0,0,0,0,1,1,1

        .section .text.pddate,"ax",@progbits
        .globl  pd_to_prodos
pd_to_prodos:
        sta     .Ltp_t
        stx     .Ltp_t+1
        lda     $02
        sta     .Ltp_t+2
        lda     $03
        sta     .Ltp_t+3
        ldy     #0
        lda     #0
        sta     ($04),y
        iny
        sta     ($04),y
        iny
        sta     ($04),y
        iny
        sta     ($04),y
        lda     .Ltp_t
        ora     .Ltp_t+1
        ora     .Ltp_t+2
        ora     .Ltp_t+3
        bne     .Ltp_go
        rts
.Ltp_go:
        lda     $04
        pha
        lda     $05
        pha
; days = t / 86400; pd_div86400 leaves the 17-bit remainder in
; $04..$06 for the minute-of-day divide below
        lda     .Ltp_t+2
        sta     $02
        lda     .Ltp_t+3
        sta     $03
        ldx     .Ltp_t+1
        lda     .Ltp_t
        jsr     pd_div86400
        sta     .Ltp_days
        stx     .Ltp_days+1
; minutes = (t mod 86400) / 60, 0..1439
        lda     $06
        sta     $02
        stz     $03
        ldx     $05
        lda     $04
        jsr     pd_div60
        sta     $0a
        stx     $0b
        pla                     ; out high -> $03
        sta     $03
        pla                     ; out low -> $02
        sta     $02
; year = 1970 + days: first whole 4-year blocks (1461 days)
        lda     #$b2
        sta     $0c
        lda     #$07
        sta     $0d
.Ltp_y4:
        lda     .Ltp_days+1
        cmp     #$05
        bne     .Ltp_y4hi
        lda     .Ltp_days
        cmp     #$b5
        bcc     .Ltp_yr
.Ltp_y4hi:
        bcc     .Ltp_yr
        lda     .Ltp_days
        sec
        sbc     #$b5
        sta     .Ltp_days
        lda     .Ltp_days+1
        sbc     #$05
        sta     .Ltp_days+1
        lda     $0c
        clc
        adc     #4
        sta     $0c
        bcc     .Ltp_y4
        inc     $0d
        bra     .Ltp_y4
; last 0..3 years
.Ltp_yr:
        lda     #$6d
        sta     $0e
        lda     #$01
        sta     $0f
        lda     $0c
        and     #3
        bne     .Ltp_ycmp
        inc     $0e
.Ltp_ycmp:
        lda     .Ltp_days
        cmp     $0e
        lda     .Ltp_days+1
        sbc     $0f
        bcc     .Ltp_mstart
        lda     .Ltp_days
        sec
        sbc     $0e
        sta     .Ltp_days
        lda     .Ltp_days+1
        sbc     $0f
        sta     .Ltp_days+1
        inc     $0c
        bne     .Ltp_yr
        inc     $0d
        bra     .Ltp_yr
; month: walk back from December with the split month-start table
.Ltp_mstart:
        lda     $0c
        and     #3
        beq     .Ltp_leap
        stz     $11
        bra     .Ltp_mset
.Ltp_leap:
        lda     #1
        sta     $11
.Ltp_mset:
        lda     #11
        sta     $10
.Ltp_month:
        ldx     $10
        lda     .Ltp_blo,x
        sta     $0e
        lda     .Ltp_bhi,x
        sta     $0f
        cpx     #2
        bcc     .Ltp_mcmp
        lda     $11
        clc
        adc     $0e
        sta     $0e
        bcc     .Ltp_mcmp
        inc     $0f
.Ltp_mcmp:
        lda     .Ltp_days
        cmp     $0e
        lda     .Ltp_days+1
        sbc     $0f
        bcs     .Ltp_mdone
        dec     $10
        bra     .Ltp_month
; ProDOS year: (year - 1900) mod 100; uint32 seconds end at 2106
.Ltp_mdone:
        lda     $0c
        sec
        sbc     #$6c
        sta     $12
        cmp     #200
        bcc     .Ltp_y100
        sec
        sbc     #200
        sta     $12
        bra     .Ltp_date
.Ltp_y100:
        cmp     #100
        bcc     .Ltp_date
        sec
        sbc     #100
        sta     $12
.Ltp_date:
        lda     .Ltp_days
        sec
        sbc     $0e
        clc
        adc     #1
        sta     $13
        lda     $12
        asl
        sta     $04
        lda     $10
        clc
        adc     #1
        tay
        lsr
        lsr
        lsr
        clc
        adc     $04
        sta     $05
        tya
        asl
        asl
        asl
        asl
        asl
        ora     $13
        sta     $04
        ldy     #0
        lda     $04
        sta     ($02),y
        iny
        lda     $05
        sta     ($02),y
; hours = minutes / 60, remainder = minutes % 60
        ldy     #0
.Ltp_hr:
        lda     $0a
        cmp     #60
        lda     $0b
        sbc     #0
        bcc     .Ltp_hrdone
        lda     $0a
        sec
        sbc     #60
        sta     $0a
        lda     $0b
        sbc     #0
        sta     $0b
        iny
        bra     .Ltp_hr
.Ltp_hrdone:
        sty     $04
        ldy     #2
        lda     $0a
        sta     ($02),y
        iny
        lda     $04
        sta     ($02),y
        rts

; ---------------------------------------------------------------------
; A2-2961: uint8_t lookup_child(char *path)
;   path rc2:rc3 -> A = 0 (ino/node now hold the child), or E_CALL (1)
;   when the caller should fall back to a full mx_lookup().
; find() calls this for every path miss.  It splits the last component,
; looks up the parent, then walks the parent's 1 KiB directory blocks from
; lk_blk for the leaf name and reads the child inode.  lk_ino/lk_blk are
; dropped by drop_paths() on every write and by pd_who() when the caller
; pid changes (A2-3552), so the cursor is per process and the resume point
; can never see stale entries.  When the name is before the hint or absent,
; the hint is cleared and the C mx_lookup() fallback returns the exact old answer.
        .section .bss
        .align  1
.Llc_leaf: .zero 2
.Llc_end:  .zero 2
.Llc_z:    .zero 4
.Llc_nlen: .zero 1

        .section .rodata
.Llc_root:
        .byte   '/',0

        .section .text.lookup,"ax",@progbits
        .globl  lookup_child
lookup_child:
        ldy     #0
        stz     $0c
        stz     $0d
        stz     $10
.Llc_scan:
        lda     ($02),y
        beq     .Llc_scanend
        cmp     #'/'
        bne     .Llc_nextc
        sty     $10
        tya
        clc
        adc     $02
        sta     $0c
        lda     $03
        adc     #0
        sta     $0d
.Llc_nextc:
        iny
        bne     .Llc_scan
        jmp     .Llc_fb
.Llc_scanend:
        lda     $0c
        ora     $0d
        bne     .Llc_hasslash
        jmp     .Llc_fb
.Llc_hasslash:
        tya
        sec
        sbc     $10
        sec
        sbc     #1
        cmp     #1
        bcs     .Llc_nz
        jmp     .Llc_fb
.Llc_nz:
        cmp     #31
        bcc     .Llc_lenok
        jmp     .Llc_fb
.Llc_lenok:
        sta     .Llc_nlen
        lda     $10
        clc
        adc     #1
        clc
        adc     $02
        sta     .Llc_leaf
        lda     #0
        adc     $03
        sta     .Llc_leaf+1
        lda     $0c
        sta     .Llc_zp
        lda     $0d
        sta     .Llc_zp+1
        ldy     #0
        lda     #0
        sta     (.Llc_zp),y
        lda     .Llc_zp
        cmp     $02
        bne     .Llc_parent
        lda     .Llc_zp+1
        cmp     $03
        bne     .Llc_parent
        lda     #<.Llc_root
        sta     $04
        lda     #>.Llc_root
        sta     $05
        bra     .Llc_dolookup
.Llc_parent:
        lda     $02
        sta     $04
        lda     $03
        sta     $05
.Llc_dolookup:
        lda     #<(pd+6)
        sta     $02
        lda     #>(pd+6)
        sta     $03
        lda     #<ino
        sta     $06
        lda     #>ino
        sta     $07
        lda     #<node
        sta     $08
        lda     #>node
        sta     $09
        jsr     mx_lookup
        pha
        ldy     #0
        lda     #'/'
        sta     (.Llc_zp),y
        pla
        cpx     #0
        beq     .Llc_lk_x0
        jmp     .Llc_fb
.Llc_lk_x0:
        cmp     #0
        beq     .Llc_lk_ok
        jmp     .Llc_fb
.Llc_lk_ok:
        lda     node+1
        and     #$f0
        cmp     #$40
        beq     .Llc_isdir
        jmp     .Llc_fb
.Llc_isdir:
        lda     #<node
        sta     $02
        lda     #>node
        sta     $03
        lda     #1
        jsr     mx_perm
        cmp     #0
        beq     .Llc_permok
        jmp     .Llc_fb
.Llc_permok:
        lda     ino
        cmp     lk_ino
        bne     .Llc_reset
        lda     ino+1
        cmp     lk_ino+1
        beq     .Llc_loop
.Llc_reset:
        lda     ino
        sta     lk_ino
        lda     ino+1
        sta     lk_ino+1
        stz     lk_blk
        stz     lk_blk+1
.Llc_loop:
        stz     $04
        lda     lk_blk
        asl     a
        asl     a
        sta     $05
        lda     lk_blk
        lsr     a
        lsr     a
        lsr     a
        lsr     a
        lsr     a
        lsr     a
        sta     $06
        lda     lk_blk+1
        asl     a
        asl     a
        ora     $06
        sta     $06
        lda     lk_blk+1
        lsr     a
        lsr     a
        lsr     a
        lsr     a
        lsr     a
        lsr     a
        sta     $07
        lda     node+8
        sec
        sbc     #0
        sta     $0c
        lda     node+9
        sbc     $05
        sta     $0d
        lda     node+10
        sbc     $06
        sta     $0e
        lda     node+11
        sbc     $07
        sta     $0f
        bcs     .Llc_ge
        jmp     .Llc_fb
.Llc_ge:
        lda     $0e
        ora     $0f
        bne     .Llc_full
        lda     $0d
        cmp     #4
        bcs     .Llc_full
        lda     $0d
        bne     .Llc_remok
        lda     $0c
        cmp     #32
        bcs     .Llc_remok
        jmp     .Llc_fb
.Llc_remok:
        lda     $0d
        sta     .Llc_end+1
        lda     $0c
        and     #$e0
        sta     .Llc_end
        bra     .Llc_getzone
.Llc_full:
        stz     .Llc_end
        lda     #4
        sta     .Llc_end+1
.Llc_getzone:
        lda     #<(pd+6)
        sta     $02
        lda     #>(pd+6)
        sta     $03
        lda     #<node
        sta     $04
        lda     #>node
        sta     $05
        stz     $06
        stz     $07
        lda     #<.Llc_z
        sta     $08
        lda     #>.Llc_z
        sta     $09
        ; A:X carry the low 16 bits of the block argument: load them after
        ; the pointer setup above (lda #>.Llc_z clobbered A with the address
        ; high byte, so mx_zone_at looked up a hole and every call fell back).
        lda     lk_blk
        ldx     lk_blk+1
        jsr     mx_zone_at
        cpx     #0
        beq     .Llc_za_x0
        jmp     .Llc_fb
.Llc_za_x0:
        cmp     #0
        beq     .Llc_za_ok
        jmp     .Llc_fb
.Llc_za_ok:
        lda     .Llc_z
        ora     .Llc_z+1
        ora     .Llc_z+2
        ora     .Llc_z+3
        bne     .Llc_zok
        jmp     .Llc_nextblk
.Llc_zok:
        lda     .Llc_z+2
        sta     $04
        lda     .Llc_z+3
        sta     $05
        lda     #<(pd+6)
        sta     $02
        lda     #>(pd+6)
        sta     $03
        ldx     .Llc_z+1
        lda     .Llc_z
        jsr     mx_cache_get
        lda     $02
        sta     .Llc_zp
        lda     $03
        sta     .Llc_zp+1
        ora     .Llc_zp
        bne     .Llc_gotzp
        jmp     .Llc_fb
.Llc_gotzp:
        jsr     mx_irq_gap
        lda     .Llc_zp
        sta     $02
        lda     .Llc_zp+1
        sta     $03
        lda     .Llc_end
        sta     $04
        lda     .Llc_end+1
        sta     $05
        lda     .Llc_leaf
        sta     $06
        lda     .Llc_leaf+1
        sta     $07
        lda     .Llc_nlen
        sta     $08
        ldx     #0
        lda     #0
        jsr     mx_dirfind
        cpx     #$80
        bcs     .Llc_nextblk
        clc
        adc     .Llc_zp
        sta     $06
        txa
        adc     .Llc_zp+1
        sta     $07
        ldy     #0
        lda     ($06),y
        sta     ino
        iny
        lda     ($06),y
        sta     ino+1
        lda     #<node
        sta     $04
        lda     #>node
        sta     $05
        lda     #<(pd+6)
        sta     $02
        lda     #>(pd+6)
        sta     $03
        lda     ino
        ldx     ino+1
        jsr     mx_read_inode
        cpx     #0
        bne     .Llc_fb
        cmp     #0
        bne     .Llc_fb
        lda     #0
        rts
.Llc_nextblk:
        inc     lk_blk
        beq     .Llc_inc_hi
        jmp     .Llc_loop
.Llc_inc_hi:
        inc     lk_blk+1
        beq     .Llc_fb
        jmp     .Llc_loop
.Llc_fb:
        stz     lk_ino
        stz     lk_ino+1
        lda     #1
        rts

        .section .zp.bss,"aw",@nobits
.Llc_zp:   .zero 2

; ---------------------------------------------------------------------
; A2-3624: compact 32-bit / 17-bit division replacing the 351 B
; __udivsi3 (pd_to_prodos's two divides and secs_up).  Input t is
; A:X:$02:$03 (mos ABI, low to high); the full 32-bit quotient comes
; back in A:X:$02:$03.  pd_div86400 also leaves the 17-bit remainder in
; $04..$06 for pd_to_prodos's minute-of-day divide.  A 32-iteration
; restoring divide with a 24-bit remainder serves both divisors (60 and
; 86400); uses only A, X, Y and rc4..rc17, keeping rc0/rc1 and
; rc18..rc31 untouched.
        .section .text.b59asm,"ax",@progbits
        .globl  pd_div60, pd_div86400
pd_div60:
        sta     $04
        stx     $05
        lda     $02
        sta     $06
        lda     $03
        sta     $07
        lda     #60
        sta     $08
        stz     $09
        stz     $0a
        bra     .Lpd_div_go
pd_div86400:
        sta     $04
        stx     $05
        lda     $02
        sta     $06
        lda     $03
        sta     $07
        lda     #$80
        sta     $08
        lda     #$51
        sta     $09
        lda     #$01
        sta     $0a
.Lpd_div_go:
        stz     $0b
        stz     $0c
        stz     $0d
        stz     $0e
        stz     $0f
        stz     $10
        stz     $11
        ldy     #32
.Lpd_div_loop:
        asl     $04
        rol     $05
        rol     $06
        rol     $07
        rol     $0b
        rol     $0c
        rol     $0d
        lda     $0d
        cmp     $0a
        bcc     .Lpd_div_skip
        bne     .Lpd_div_take
        lda     $0c
        cmp     $09
        bcc     .Lpd_div_skip
        bne     .Lpd_div_take
        lda     $0b
        cmp     $08
        bcc     .Lpd_div_skip
.Lpd_div_take:
        lda     $0b
        sec
        sbc     $08
        sta     $0b
        lda     $0c
        sbc     $09
        sta     $0c
        lda     $0d
        sbc     $0a
        sta     $0d
        sec
        bra     .Lpd_div_q
.Lpd_div_skip:
        clc
.Lpd_div_q:
        rol     $0e
        rol     $0f
        rol     $10
        rol     $11
        dey
        bne     .Lpd_div_loop
        lda     $0b               ; remainder low/mid/high -> $04..$06
        sta     $04
        lda     $0c
        sta     $05
        lda     $0d
        sta     $06
        lda     $0e
        ldx     $0f
        ldy     $10
        sty     $02
        ldy     $11
        sty     $03
        rts

; ---------------------------------------------------------------------
; A2-3635: mx_zone_slot_dbl in 65C02 assembly (Bank-59 headroom reclaim).
; int mx_zone_slot_dbl(mx_fs_t *fs, mx_inode_t *in, uint32_t block, int mut,
;                      uint8_t **slot_out)
;   fs rc2:rc3, in rc4:rc5, block A:X:rc6:rc7, mut rc8, slot_out rc10:rc11
;   -> A:X = 0 (MX_OK), -5 (MX_EIO) or -28 (MX_ENOSPC); *slot_out set.
;   Mirrors minix_ro.c C reference; host build keeps C.
        ; Bank 59 uses main zero page while kernel high ZP starts at $D0;
        ; base .zp.bss is 42 B ($A0-$CA), so keep only these 6 bytes in ZP
        ; ($A0-$CF total) and put the rest in the bank's .bss below.
        .section .zp.bss,"aw",@nobits
.Ldbl_z:    .zero 4
.Ldbl_ptr:  .zero 2

        .section .bss,"aw",@nobits
.Ldbl_fs:   .zero 2
.Ldbl_in:   .zero 2
.Ldbl_out:  .zero 2
.Ldbl_idx:  .zero 2
.Ldbl_off:  .zero 2
.Ldbl_sub:  .zero 4
        ; A2-3638/A2-3649/A2-3660: restore the pre-reclaim .bss alignment.
        ; The earlier reclaims moved the following .bss symbols (the cached
        ; zone buffers used by the kernel bulk-copy LDA abs,X loops, adding
        ; page-cross cycles to ls -al /bin).  A2-3651's 71 B pad put pd and
        ; the cache data back on their original page offsets; A2-3660's
        ; alias-invalidation text grows .text by 39 B plain / 3 B tmpfs, so
        ; the per-variant pad (32 plain / 68 tmpfs) keeps pd/resolved/scratch
        ; at the same addresses and keeps the 2,090 B plain / 2,110 B tmpfs
        ; Bank-59 headroom.  The build passes -Wa,-defsym,A2_TMPFS=1 for the
        ; merged tmpfs bank; test-b59-asm.sh takes the plain branch.
        .ifdef  A2_TMPFS
        .zero   68
        .else
        .zero   32
        .endif

        .section .text.b59asm_dbl,"ax",@progbits
        .globl  mx_zone_slot_dbl
mx_zone_slot_dbl:
        stx     .Ldbl_idx
        stz     .Ldbl_idx+1
        asl     .Ldbl_idx
        rol     .Ldbl_idx+1
        asl     .Ldbl_idx
        rol     .Ldbl_idx+1
        sta     .Ldbl_off
        stz     .Ldbl_off+1
        asl     .Ldbl_off
        rol     .Ldbl_off+1
        asl     .Ldbl_off
        rol     .Ldbl_off+1
        lda     $02
        sta     .Ldbl_fs
        lda     $03
        sta     .Ldbl_fs+1
        lda     $04
        sta     .Ldbl_in
        lda     $05
        sta     .Ldbl_in+1
        lda     $0a
        sta     .Ldbl_out
        lda     $0b
        sta     .Ldbl_out+1
        jsr     .Ldbl_load_in8
        lda     $08
        bne     .Ldbl_rw
.Ldbl_ro:
        lda     .Ldbl_z
        ora     .Ldbl_z+1
        ora     .Ldbl_z+2
        ora     .Ldbl_z+3
        beq     .Ldbl_set_hole
        jsr     .Ldbl_valid
        bne     .Ldbl_ret_eio
        jsr     .Ldbl_fetch_ro
        bne     .Ldbl_ret_eio
        jsr     .Ldbl_add_idx
        jsr     .Ldbl_read_sub
        beq     .Ldbl_set_hole
        jsr     .Ldbl_valid
        bne     .Ldbl_ret_eio
        jsr     .Ldbl_fetch_ro
        bne     .Ldbl_ret_eio
        jmp     .Ldbl_finish
.Ldbl_set_hole:
        lda     .Ldbl_out
        sta     $04
        lda     .Ldbl_out+1
        sta     $05
        ldy     #0
        lda     #0
        sta     ($04),y
        iny
        sta     ($04),y
        lda     #0
        tax
        rts
.Ldbl_ret_eio:
        lda     #$fb
        ldx     #$ff
        rts
.Ldbl_ret_enospc:
        lda     #$e4
        ldx     #$ff
        rts
.Ldbl_rw:
        lda     .Ldbl_z
        ora     .Ldbl_z+1
        ora     .Ldbl_z+2
        ora     .Ldbl_z+3
        bne     .Lrw_existing
        jsr     .Ldbl_alloc
        beq     .Ldbl_ret_enospc
        jsr     .Ldbl_store_in8
        jsr     .Ldbl_fetch_mut
        bne     .Ldbl_ret_eio
        jsr     .Ldbl_zero_ptr
        stz     .Ldbl_z
        stz     .Ldbl_z+1
        stz     .Ldbl_z+2
        stz     .Ldbl_z+3
        bra     .Lrw_sub_zero
.Lrw_existing:
        jsr     .Ldbl_fetch_mut
        bne     .Ldbl_ret_eio
        jsr     .Ldbl_add_idx
        jsr     .Ldbl_read_sub
        bne     .Lrw_sub_nonzero
.Lrw_sub_zero:
        jsr     .Ldbl_alloc
        beq     .Ldbl_ret_enospc
        ldx     #3
.Lrw_cpy_zs:
        lda     .Ldbl_z,x
        sta     .Ldbl_sub,x
        dex
        bpl     .Lrw_cpy_zs
        jsr     .Ldbl_load_in8
        jsr     .Ldbl_fetch_mut
        bne     .Ldbl_ret_eio
        jsr     .Ldbl_add_idx
        ldy     #3
        ldx     #3
.Lrw_wr_sub:
        lda     .Ldbl_sub,x
        sta     (.Ldbl_ptr),y
        dey
        dex
        bpl     .Lrw_wr_sub
        ldx     #3
.Lrw_cpy_sz:
        lda     .Ldbl_sub,x
        sta     .Ldbl_z,x
        dex
        bpl     .Lrw_cpy_sz
        jsr     .Ldbl_fetch_mut
        bne     .Ldbl_ret_eio
        jsr     .Ldbl_zero_ptr
        bra     .Ldbl_finish
.Lrw_sub_nonzero:
        jsr     .Ldbl_fetch_mut
        bne     .Ldbl_ret_eio
.Ldbl_finish:
        lda     .Ldbl_ptr
        clc
        adc     .Ldbl_off
        sta     .Ldbl_ptr
        lda     .Ldbl_ptr+1
        adc     .Ldbl_off+1
        sta     .Ldbl_ptr+1
        lda     .Ldbl_out
        sta     $04
        lda     .Ldbl_out+1
        sta     $05
        ldy     #0
        lda     .Ldbl_ptr
        sta     ($04),y
        iny
        lda     .Ldbl_ptr+1
        sta     ($04),y
.Ldbl_ret_ok:
        lda     #0
        tax
        rts
.Ldbl_load_in8:
        lda     .Ldbl_in
        sta     $04
        lda     .Ldbl_in+1
        sta     $05
        ldy     #59
        ldx     #3
.Lli8:  lda     ($04),y
        sta     .Ldbl_z,x
        dey
        dex
        bpl     .Lli8
        rts
.Ldbl_store_in8:
        lda     .Ldbl_in
        sta     $04
        lda     .Ldbl_in+1
        sta     $05
        ldy     #59
        ldx     #3
.Lsi8:  lda     .Ldbl_z,x
        sta     ($04),y
        dey
        dex
        bpl     .Lsi8
        rts
.Ldbl_alloc:
        lda     .Ldbl_fs
        sta     $02
        lda     .Ldbl_fs+1
        sta     $03
        jsr     mx_alloc_zone_for_slot
        sta     .Ldbl_z
        stx     .Ldbl_z+1
        lda     $02
        sta     .Ldbl_z+2
        lda     $03
        sta     .Ldbl_z+3
        lda     .Ldbl_z
        ora     .Ldbl_z+1
        ora     .Ldbl_z+2
        ora     .Ldbl_z+3
        rts
.Ldbl_fetch_mut:
        lda     .Ldbl_fs
        sta     $02
        lda     .Ldbl_fs+1
        sta     $03
        lda     .Ldbl_z+2
        sta     $04
        lda     .Ldbl_z+3
        sta     $05
        ldx     .Ldbl_z+1
        lda     .Ldbl_z
        jsr     mx_cache_get_mut
        lda     $02
        sta     .Ldbl_ptr
        lda     $03
        sta     .Ldbl_ptr+1
        lda     $02
        ora     $03
        beq     .Lfetch_fail
        lda     #0
        rts
.Ldbl_fetch_ro:
        lda     .Ldbl_fs
        sta     $02
        lda     .Ldbl_fs+1
        sta     $03
        lda     .Ldbl_z+2
        sta     $04
        lda     .Ldbl_z+3
        sta     $05
        ldx     .Ldbl_z+1
        lda     .Ldbl_z
        jsr     mx_cache_get
        lda     $02
        sta     .Ldbl_ptr
        lda     $03
        sta     .Ldbl_ptr+1
        lda     $02
        ora     $03
        beq     .Lfetch_fail
        lda     #0
        rts
.Lfetch_fail:
        lda     #1
        rts
.Ldbl_zero_ptr:
        lda     .Ldbl_ptr
        sta     $02
        lda     .Ldbl_ptr+1
        sta     $03
        stz     $04
        lda     #4
        sta     $05
        lda     #0
        tax
        jsr     mx_zero
        rts
.Ldbl_add_idx:
        lda     .Ldbl_ptr
        clc
        adc     .Ldbl_idx
        sta     .Ldbl_ptr
        lda     .Ldbl_ptr+1
        adc     .Ldbl_idx+1
        sta     .Ldbl_ptr+1
        rts
.Ldbl_read_sub:
        ldy     #3
        ldx     #3
.Lrs:   lda     (.Ldbl_ptr),y
        sta     .Ldbl_z,x
        dey
        dex
        bpl     .Lrs
        lda     .Ldbl_z
        ora     .Ldbl_z+1
        ora     .Ldbl_z+2
        ora     .Ldbl_z+3
        rts
.Ldbl_valid:
        lda     .Ldbl_z
        ora     .Ldbl_z+1
        ora     .Ldbl_z+2
        ora     .Ldbl_z+3
        beq     .Lv_ok
        lda     .Ldbl_fs
        sta     $04
        lda     .Ldbl_fs+1
        sta     $05
        ldy     #23
        lda     ($04),y
        cmp     .Ldbl_z+3
        bcc     .Lv_invalid
        bne     .Lv_check_first
        dey
        lda     ($04),y
        cmp     .Ldbl_z+2
        bcc     .Lv_invalid
        bne     .Lv_check_first
        dey
        lda     ($04),y
        cmp     .Ldbl_z+1
        bcc     .Lv_invalid
        bne     .Lv_check_first
        dey
        lda     ($04),y
        cmp     .Ldbl_z
        bcc     .Lv_invalid
        beq     .Lv_invalid
.Lv_check_first:
        lda     .Ldbl_z+2
        ora     .Ldbl_z+3
        bne     .Lv_ok
        ldy     #13
        lda     ($04),y
        cmp     .Ldbl_z+1
        bcc     .Lv_ok
        bne     .Lv_invalid
        ldy     #12
        lda     ($04),y
        cmp     .Ldbl_z
        bcc     .Lv_ok
        beq     .Lv_ok
.Lv_invalid:
        lda     #1
        rts
.Lv_ok:
        lda     #0
        rts
