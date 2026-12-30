; RamFactor 8M 65C02 direct absolute $C0F3 transfer loops (GH #78 / A2-4047).
;
; Staged HOST-only prototype: assembled by tests/host and measured with the
; cycle-accurate vrEmu6502 harness.  Default slot is 7 ($C0F0-$C0F3,
; development hardware); override RF8M_SLOT for another 1..7 slot (never slot 3).
; Every DATA access
; is a single `lda abs` or `sta abs` -- no read-modify-write, no double read.
;
; Zero-page ABI (fixed, no kernel state):
;   RF_DST   = $10/$11 : RAM buffer pointer
;   RF_LEN   = $12     : chunk length 1..256 (0 encodes 256)
;   RF_ADR_L = $14     : 24-bit card byte address low
;   RF_ADR_M = $15     : 24-bit card byte address middle
;   RF_ADR_H = $16     : 24-bit card byte address high (bit 7 always 0)
; Clobbers A, X, Y; preserves the interrupt flag (never executes SEI).

.ifndef RF8M_SLOT
RF8M_SLOT = 7
.endif

RF_ADDRL = $C080 + RF8M_SLOT * 16
RF_ADDRM = RF_ADDRL + 1
RF_ADDRH = RF_ADDRL + 2
RF_DATA  = RF_ADDRL + 3

RF_DST   = $10
RF_LEN   = $12
RF_ADR_L = $14
RF_ADR_M = $15
RF_ADR_H = $16

; Benchmark driver parameters (table of 3-byte chunk addresses at $0300).
BENCH_TABLE  = $0300
BENCH_N      = $20          ; 16-bit entry count
BENCH_DST    = $22          ; 16-bit RAM buffer pointer
BENCH_SHAPE  = $24          ; 0 simple, 1 unroll4, 2 unroll8
BENCH_DIR    = $25          ; 0 card->RAM read, 1 RAM->card write
BENCH_SEEKS  = $26          ; 1 = write ADDRL/M/H before each chunk
BENCH_SKIP   = $27          ; 1 = skip copy body (setup cycles only)
BENCH_LEN    = $28          ; chunk length 1..255 (0 = 256)
BENCH_PTR    = $2A          ; 16-bit table cursor

.segment "CODE"

.export rf8m_seek24
.export rf8m_copy_in_simple, rf8m_copy_in_unroll4, rf8m_copy_in_unroll8
.export rf8m_copy_out_simple, rf8m_copy_out_unroll4, rf8m_copy_out_unroll8
.export rf8m_bench_main

; ---------------------------------------------------------------------------
; Seek: exactly three direct absolute register writes, no address readback.
rf8m_seek24:
    lda RF_ADR_L
    sta RF_ADDRL
    lda RF_ADR_M
    sta RF_ADDRM
    lda RF_ADR_H
    sta RF_ADDRH
    rts

; ---------------------------------------------------------------------------
; Card -> RAM (reads $C0F3 once per byte and stores to (RF_DST),Y).
rf8m_copy_in_simple:
    ldy #0
    ldx RF_LEN
    beq @in256_s
@in_s:
    lda RF_DATA
    sta (RF_DST),y
    iny
    dex
    bne @in_s
    rts
@in256_s:
    lda RF_DATA
    sta (RF_DST),y
    iny
    bne @in256_s
    rts

rf8m_copy_in_unroll4:
    ldy #0
    ldx RF_LEN
    beq @in256_u4
    cpx #4
    bcc @tail_u4
@loop_u4:
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    dex
    dex
    dex
    dex
    cpx #4
    bcs @loop_u4
@tail_u4:
    cpx #0
    beq @done_u4
@tail_loop_u4:
    lda RF_DATA
    sta (RF_DST),y
    iny
    dex
    bne @tail_loop_u4
@done_u4:
    rts
@in256_u4:
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    bne @in256_u4
    rts

rf8m_copy_in_unroll8:
    ldy #0
    ldx RF_LEN
    beq @in256_u8
    cpx #8
    bcc @tail_u8
@loop_u8:
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    dex
    dex
    dex
    dex
    dex
    dex
    dex
    dex
    cpx #8
    bcs @loop_u8
@tail_u8:
    cpx #0
    beq @done_u8
@tail_loop_u8:
    lda RF_DATA
    sta (RF_DST),y
    iny
    dex
    bne @tail_loop_u8
@done_u8:
    rts
@in256_u8:
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    lda RF_DATA
    sta (RF_DST),y
    iny
    bne @in256_u8
    rts

; ---------------------------------------------------------------------------
; RAM -> card (reads (RF_DST),Y once per byte and writes $C0F3 once).
rf8m_copy_out_simple:
    ldy #0
    ldx RF_LEN
    beq @out256_s
@out_s:
    lda (RF_DST),y
    sta RF_DATA
    iny
    dex
    bne @out_s
    rts
@out256_s:
    lda (RF_DST),y
    sta RF_DATA
    iny
    bne @out256_s
    rts

rf8m_copy_out_unroll4:
    ldy #0
    ldx RF_LEN
    beq @out256_u4
    cpx #4
    bcc @otail_u4
@oloop_u4:
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    dex
    dex
    dex
    dex
    cpx #4
    bcs @oloop_u4
@otail_u4:
    cpx #0
    beq @odone_u4
@otail_loop_u4:
    lda (RF_DST),y
    sta RF_DATA
    iny
    dex
    bne @otail_loop_u4
@odone_u4:
    rts
@out256_u4:
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    bne @out256_u4
    rts

rf8m_copy_out_unroll8:
    ldy #0
    ldx RF_LEN
    beq @out256_u8
    cpx #8
    bcc @otail_u8
@oloop_u8:
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    dex
    dex
    dex
    dex
    dex
    dex
    dex
    dex
    cpx #8
    bcs @oloop_u8
@otail_u8:
    cpx #0
    beq @odone_u8
@otail_loop_u8:
    lda (RF_DST),y
    sta RF_DATA
    iny
    dex
    bne @otail_loop_u8
@odone_u8:
    rts
@out256_u8:
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    lda (RF_DST),y
    sta RF_DATA
    iny
    bne @out256_u8
    rts

; ---------------------------------------------------------------------------
; Deterministic benchmark driver: walks the chunk-address table at $0300 and
; runs production-shaped chunk setup (ADDR seek + 256 B copy) without
; duplicating any DATA access.
rf8m_bench_main:
    lda #<BENCH_TABLE
    sta BENCH_PTR
    lda #>BENCH_TABLE
    sta BENCH_PTR+1
@next_entry:
    lda BENCH_N
    ora BENCH_N+1
    beq @bench_done
    ldy #0
    lda (BENCH_PTR),y
    sta RF_ADR_L
    iny
    lda (BENCH_PTR),y
    sta RF_ADR_M
    iny
    lda (BENCH_PTR),y
    sta RF_ADR_H
    clc
    lda BENCH_PTR
    adc #3
    sta BENCH_PTR
    bcc @noinc
    inc BENCH_PTR+1
@noinc:
    lda BENCH_N
    sec
    sbc #1
    sta BENCH_N
    bcs @nodec
    dec BENCH_N+1
@nodec:
    lda BENCH_DST
    sta RF_DST
    lda BENCH_DST+1
    sta RF_DST+1
    lda BENCH_LEN
    sta RF_LEN
    lda BENCH_SEEKS
    beq @skip_seek
    jsr rf8m_seek24
@skip_seek:
    lda BENCH_SKIP
    bne @next_entry
    lda BENCH_DIR
    bne @do_write
    lda BENCH_SHAPE
    beq @read_simple
    cmp #1
    beq @read_u4
    jsr rf8m_copy_in_unroll8
    bra @next_entry
@read_simple:
    jsr rf8m_copy_in_simple
    bra @next_entry
@read_u4:
    jsr rf8m_copy_in_unroll4
    bra @next_entry
@do_write:
    lda BENCH_SHAPE
    beq @write_simple
    cmp #1
    beq @write_u4
    jsr rf8m_copy_out_unroll8
    bra @next_entry
@write_simple:
    jsr rf8m_copy_out_simple
    bra @next_entry
@write_u4:
    jsr rf8m_copy_out_unroll4
    bra @next_entry
@bench_done:
    rts
