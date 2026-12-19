; zx02b.s -- BOUNDED ZX02 decoder for NMOS 6502 (ca65).
;
; Derived from zx02-optim.asm by DMSC (https://github.com/dmsc/zx02,
; commit 7ffa0e7; MIT license, third_party/decoders/zx02/LICENSE):
; (c) 2022 DMSC. Changes (apple2-lab, 2026): ca65 syntax, caller-supplied
; zero page, and four bound checks that keep malformed input inside
; validated memory:
;   * output: at every output page crossing, the new page must be below
;     zb_dlim (first page past the validated destination; the caller
;     validates whole pages, so the last partial page is writable RAM);
;   * input: at every input page crossing, below zb_slim (first page past
;     the compressed buffer);
;   * match source: every new match distance must not exceed the bytes
;     written so far (dst - zb_base), so back-references only read memory
;     this decode has written (never ROM or I/O, no wrap).
; Extra cost: ~45 cycles per new offset, ~20 per page crossing.
;
; The includer defines, in zero page: zb_offhi, zb_src (2), zb_dst (2),
; zb_bitr, zb_pntr (2); absolute: zb_dlim, zb_slim (pages), zb_base (2,
; the output start), zb_t (2, scratch) and zb_atlim (1).
; Call zx02b_decode with zb_src/zb_dst set. Return: C clear = done,
; zb_dst = end (one past the last byte); C set = refused (A = 1 output
; bound, 2 input bound, 3 bad back-reference), output partial.

zx02b_decode:
        lda #$00                ; initial offset 1 (offset - 1 = 0, low byte EOR $FF)
        sta zb_offhi
        sta zb_atlim
        lda #$FF
        sta zb_pntr
        lda #$80
        sta zb_bitr
        ldy #0
        ldx #0

; Decode literal: Copy next N bytes from compressed file
;    Elias(length)  byte[1]  byte[2]  ...  byte[N]
@decode_literal:
        inx
        jsr @get_elias
        lda zb_atlim            ; output already filled to the limit page
        bne @full
@cop0:  lda (zb_src),y
        inc zb_src
        bne :+
        jsr @src_page
:       sta (zb_dst),y
        inc zb_dst
        bne :+
        jsr @dst_page
:       dex
        bne @cop0
        asl zb_bitr
        bcc @repeat
        jmp @new_offset
@full:  lda #1                  ; a copy would start past the output
        sec
        rts
@badref:                        ; bad back-reference (kept in branch range)
        lda #3
        sec
        rts
@badref_p:
        plp
        jmp @badref

; Copy from last offset (repeat N bytes from last offset)
;    Elias(length)
@repeat:
        inx
        jsr @get_elias
@copy:  lda zb_atlim            ; (LDA keeps the carry)
        bne @full
        lda zb_dst+1
        sbc zb_offhi            ; C=0 from get_elias
        sta zb_pntr+1
@cop1:  ldy zb_dst
        lda (zb_pntr),y
        ldy #0
        sta (zb_dst),y
        inc zb_dst
        bne :+
        jsr @dst_page
        inc zb_pntr+1
:       dex
        bne @cop1
        asl zb_bitr
        bcc @decode_literal

; Copy from new offset (repeat N bytes from new offset)
;    Elias(MSB(offset))  LSB(offset)  Elias(length-1)
@new_offset:
        inx
        jsr @get_elias
        beq @exit               ; a 0 signals the end
        dex
        txa
        lsr a
        sta zb_offhi
        lda (zb_src),y
        inc zb_src
        bne :+
        jsr @src_page
:       ror a
        eor #$FF
        sta zb_pntr
; New distance D = offhi:~pntr + 1 must not exceed the bytes written so
; far (dst - base): back-references then only read this decode's output,
; never earlier memory, ROM or I/O, and cannot wrap. Repeat matches reuse
; a distance that was valid when it was set, and the written length only
; grows (the stream starts with a literal, so the initial D=1 is valid).
; Carry (the first length bit, from ror) is preserved.
        php
        eor #$FF
        sta zb_t                ; D - 1 = offhi:zb_t
        lda zb_dst
        sec
        sbc zb_base
        tax
        lda zb_dst+1
        sbc zb_base+1           ; written = A:X (dst >= base always)
        cpx zb_t                ; written - (D-1) >= 1 ?
        sbc zb_offhi
        bcc @badref_p
        bne @dok
        cpx zb_t
        beq @badref_p
@dok:   plp
        ldx #1
        jsr @elias_skip1
        inx
        bcc @copy               ; C=0 from get_elias (ZX02 invariant)

; Read an elias-gamma interlaced code.
@elias_get:
        asl zb_bitr
        rol a
        tax
@get_elias:
        asl zb_bitr
        bne @elias_skip1
        lda (zb_src),y
        inc zb_src
        bne :+
        jsr @src_page
:       rol a
        sta zb_bitr
@elias_skip1:
        txa
        bcs @elias_get
@exit:  clc
        rts

; Page crossings preserve A, X and the flags: the decoder relies on the
; carry across them (ror after the offset byte, rol after a bit refill).
@src_page:
        inc zb_src+1
        php
        pha
        lda zb_src+1
        cmp zb_slim
        bcs @badsrc
        pla
        plp
        rts
; Entering the limit page is allowed only right after the last byte of a
; run (X = 1 before the loop's DEX): the output may end exactly at a page
; boundary. Any later copy is refused at its start (zb_atlim).
@dst_page:
        inc zb_dst+1
        php
        pha
        lda zb_dst+1
        cmp zb_dlim
        bcc @dok2
        bne @baddst             ; past the limit page
        cpx #2
        bcs @baddst             ; more bytes of this run would land there
        lda #1
        sta zb_atlim
@dok2:  pla
        plp
        rts
@baddst:
        pla
        plp
        pla                     ; drop the page routine's return address
        pla
        lda #1
        sec
        rts
@badsrc:
        pla
        plp
        pla
        pla
        lda #2
        sec
        rts
