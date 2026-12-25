; A2-3672: standalone 65C02 Slot-1 WPU offload bench + stock software fallback.
;
; Slot-1 armed A2Pico2 window ($C090-$C09F, see wpu_a2pico2_slot1_fast.h):
;   $C090 ID0 'W' (0x57)   $C091 ID1 'P' (0x50)   $C092 SLOT=1   $C093 CAPS=0x1F (A2-3684: +CAP_STREAM)
;   $C094 STATUS ro (DONE=$80, BUSY=$40, ERR=$20, code=bits4..0)
;   $C095 CTRL wo (START=$80, CLEAR=$02, RESET=$01)
;   $C096 FIFO rw: write=input byte, read=next output byte
;   $C097 OP rw (1=CRC32, 2=SHA256)
;   $C098/$C099 IN_LEN lo/hi (u16 LE staged length)
;   $C09A..$C09D RESULT ro u32 LE scalar result
;   $C09E/$C09F OUT_LEN lo/hi (FIFO output bytes: CRC32=4, SHA256=32)
;
; Guest protocol order is CTRL.RESET (clean stale staged/BUSY/DONE state),
; FIFO payload, OP, IN_LEN, CTRL.START, poll STATUS for DONE|ERR, then require
; OUT_LEN to equal 4 (CRC32) or 32 (SHA256) and drain exactly that many bytes
; from FIFO.  CTRL.RESET is also written after timeout, STATUS.ERR, or a bad
; OUT_LEN.  The feed loop is fully unrolled per 256-byte page
; (LDA (ptr),Y / STA $C096 / INY) and has a separate unrolled 64-byte tail plus
; a bounded generic tail.  Polling is bounded to 256 STATUS reads so a dead card
; cannot hang the guest.
;
; Entry points / host-test contract:
;   start        A2BENCH entry at $0800: prints one report through COUT ($FDED).
;                Uses $5000-$5FFF payload, $6000-$62FF work, $7000 SHA save,
;                $7100 output.  Before each mode-1 run OUT is poisoned with the
;                complement of SAVE_SW, so a WPU timeout/ERR/short-or-empty drain
;                cannot leave the software digest matching itself; ok is forced 0
;                on FLAGS bit2 or nonzero ERRCODE.  Avoids A2BENCH CSW ($36/$37)
;                and the monitor $20-$2F window; uses only ZP $00-$03, $10-$1F,
;                $50-$5F and $60-$9F (live flags/scratch/CRC state are in
;                $70-$7C, inside the A2BENCH run_guarded saved/restored window).
;                Ends with RTS at start_exit.
;   bench_entry  Params: $00 OP (1 CRC32, 2 SHA256), $01 mode (0 software,
;                1 auto offload), $02/$03 length LE16.  Input bytes are read
;                from $5000.  Output bytes land at $7100 (4 B LE for CRC32,
;                32 B for SHA256).  Flags $70: bit0 Slot-1 probe present,
;                bit1 WPU used, bit2 error; $71 last STATUS, $72 error code.
;                Ends with RTS at bench_done.
;   Probe        Reads $C090..$C093 and accepts only 57 50 01 0F.  Absent or
;                nonmatching Slot-1 cleanly falls back to stock 65C02 code.
;
; Memory map (all inside the $0800-$7FFF A2BENCH program window):
;   $0800        code/tables (ends well below $5000)
;   $5000-$5FFF  deterministic 4096-byte payload (byte[i]=0x11+29*i mod 256)
;   $6000-$62FF  software SHA-256 state/W/vars/tail scratch
;   $7000-$703F  saved software digest/result
;   $7100-$711F  result output buffer
;
        .setcpu "65C02"

; --- Slot-1 armed A2Pico2 fast plane registers ----------------------------
S1_ID0      = $C090
S1_ID1      = $C091
S1_SLOT     = $C092
S1_CAPS     = $C093
S1_STATUS   = $C094
S1_CTRL     = $C095
S1_FIFO     = $C096
S1_OP       = $C097
S1_LENLO    = $C098
S1_LENHI    = $C099
S1_OUTLEN   = $C09E
S1_OUTLENHI = $C09F

; --- high-RAM buffers (clear of A2BENCH resident $8000-$BEFF) --------------
BUF         = $5000
OUT         = $7100
SAVE_SW     = $7000

; --- software SHA-256 work area --------------------------------------------
SHA_H       = $6000                 ; 8 big-endian u32 words (32 B)
SHA_W       = $6020                 ; 64 big-endian u32 schedule words (256 B)
VA          = $6120
VB          = $6124
VC          = $6128
VD          = $612C
VE          = $6130
VF          = $6134
VG          = $6138
VH          = $613C
T1          = $6140
T2          = $6144
TNE         = $6148
TNA         = $614C
TMP1        = $6150
TMP2        = $6154
TMP3        = $6158
TMP4        = $615C
IN4         = $6180
ROT         = $6184
SHIFT_TMP   = $6188
SHA_TAIL    = $61A0                 ; up to 128 B of padding blocks

; --- zero page: avoids A2BENCH CSW ($36/$37) and the monitor $20-$2F window;
; live flags/scratch/CRC state are in $70-$7C, inside the $60-$9F run_guarded
; window that A2BENCH saves/restores around the test program. ---
PARAM_OP    = $00
PARAM_MODE  = $01
PARAM_LENLO = $02
PARAM_LENHI = $03

PTR_LO      = $10
PTR_HI      = $11
INLEN_LO    = $12
INLEN_HI    = $13
BLKPTR_LO   = $18
BLKPTR_HI   = $19
REM_LO      = $1A
REM_HI      = $1B
ORIG_LO     = $1C
ORIG_HI     = $1D
BITS_LO     = $1E
BITS_HI     = $1F

SRC         = $50
DST         = $52
SHCNT       = $54

; schedule pointers / round pointers
PI          = $60
PI15        = $62
PI2         = $64
PI16        = $66
PI7         = $68
EXT_CNT     = $6A
RND_CNT     = $6B
PW          = $6C
PK          = $6E

; live report state / scratch / software CRC state inside $60-$9F (free
; bytes from $70-$83; A2BENCH run_guarded saves/restores all of $60-$9F).
FLAGS       = $70
STATUS_LAST = $71
ERRCODE     = $72
PROBE_OK    = $73
PROBE_CAPS  = $74
PASS_FLAG   = $75
OK_FLAG     = $76
SCRATCH0    = $77
SCRATCH1    = $78
CRC_STATE   = $79                 ; 4 bytes $79-$7C (CRC32 running state)

; misc print/table pointers (still in A2BENCH-preserved $60-$9F range)
PTR4        = $84
SIZE_STR    = $8A
SIZE_CNT    = $8C
SIZE_TABP   = $8E
STRPTR      = $90

        .export start, start_exit, bench_entry, bench_done
        .export seg_ctrl1_start, seg_ctrl1_end, seg_feed_start, seg_feed_end
        .export seg_ctrl_start, seg_ctrl_end, seg_poll_start, seg_poll_end
        .export seg_drain_start, seg_drain_end

; ==========================================================================
; Helper macros for fixed/pointer 32-bit operations (big-endian storage).
; ==========================================================================
.macro SET_SRC_LABEL lbl
        lda #<(lbl)
        sta SRC
        lda #>(lbl)
        sta SRC+1
.endmacro

.macro SET_DST_LABEL lbl
        lda #<(lbl)
        sta DST
        lda #>(lbl)
        sta DST+1
.endmacro

.macro SET_SRC_ZP zpv
        lda zpv
        sta SRC
        lda zpv+1
        sta SRC+1
.endmacro

.macro SET_DST_ZP zpv
        lda zpv
        sta DST
        lda zpv+1
        sta DST+1
.endmacro

.macro SET_PTR zpv, addr
        lda #<(addr)
        sta zpv
        lda #>(addr)
        sta zpv+1
.endmacro

.macro COPY32 src, dst
        SET_SRC_LABEL src
        SET_DST_LABEL dst
        jsr mem_copy32
.endmacro

.macro XOR32 dst, src
        SET_SRC_LABEL src
        SET_DST_LABEL dst
        jsr mem_xor32
.endmacro

.macro AND32 dst, src
        SET_SRC_LABEL src
        SET_DST_LABEL dst
        jsr mem_and32
.endmacro

.macro ADD32 dst, src
        SET_SRC_LABEL src
        SET_DST_LABEL dst
        jsr mem_add32
.endmacro

.macro ROTR src, dst, n
        SET_SRC_LABEL src
        SET_DST_LABEL dst
        lda #n
        sta SHCNT
        jsr mem_rotr32
.endmacro

.macro ROTR_PTR srcptr, dstlbl, n
        SET_SRC_ZP srcptr
        SET_DST_LABEL dstlbl
        lda #n
        sta SHCNT
        jsr mem_rotr32
.endmacro

.macro SHR_PTR srcptr, dstlbl, n
        SET_SRC_ZP srcptr
        SET_DST_LABEL dstlbl
        lda #n
        sta SHCNT
        jsr mem_shr32
.endmacro

.macro INC_PTR4 zpv
        lda zpv
        clc
        adc #4
        sta zpv
        lda zpv+1
        adc #0
        sta zpv+1
.endmacro

.macro PSTR lbl
        lda #<lbl
        sta STRPTR
        lda #>lbl
        sta STRPTR+1
        jsr print_str
.endmacro

; ==========================================================================
; START segment: A2BENCH entry ($0800), report generator.
; ==========================================================================
        .segment "START"
start:
        jsr probe_only
        sta PROBE_OK
        PSTR str_hdr1
        lda PROBE_OK
        jsr print_digit
        PSTR str_hdr2
        lda PROBE_CAPS
        jsr print_hex_byte
        jsr print_cr

        ; Fill 4096-byte deterministic payload: byte[i] = (0x11 + 29*i) & 0xFF.
        lda #<BUF
        sta PTR_LO
        lda #>BUF
        sta PTR_HI
        lda #$11
        ldy #0
        ldx #16
fill_page:
fill_byte:
        sta (PTR_LO),Y
        clc
        adc #$1D
        iny
        bne fill_byte
        inc PTR_HI
        dex
        bne fill_page

        lda #1
        sta PASS_FLAG
        SET_PTR SIZE_TABP, size_table
        lda #4
        sta SIZE_CNT
size_loop:
        ldy #0
        lda (SIZE_TABP),Y
        sta PARAM_LENLO
        iny
        lda (SIZE_TABP),Y
        sta PARAM_LENHI
        iny
        lda (SIZE_TABP),Y
        sta SIZE_STR
        iny
        lda (SIZE_TABP),Y
        sta SIZE_STR+1
        INC_PTR4 SIZE_TABP
        jsr report_size
        dec SIZE_CNT
        bne size_loop

        PSTR str_pass
        lda PASS_FLAG
        jsr print_digit
        jsr print_cr
        jmp start_exit
start_exit:
        rts

; Probe helper for the header; bench_entry has the same probe inline so its
; cycles are part of the measured control segment.
probe_only:
        lda S1_ID0
        cmp #$57
        bne probe_only_fail
        lda S1_ID1
        cmp #$50
        bne probe_only_fail
        lda S1_SLOT
        cmp #$01
        bne probe_only_fail
        lda S1_CAPS
        sta PROBE_CAPS
        cmp #$1F
        bne probe_only_fail
        lda #1
        rts
probe_only_fail:
        lda S1_CAPS
        sta PROBE_CAPS
        lda #0
        rts

; Report one size: software vs auto/offload for CRC32 and SHA256.
report_size:
        ; ---- CRC32 ----
        lda #1
        sta PARAM_OP
        stz PARAM_MODE
        jsr bench_entry
        jsr save_sw4
        lda FLAGS
        and #$01
        bne crc_run_wpu
        jsr restore_sw4
        lda #1
        sta OK_FLAG
        bra crc_cmp_done
crc_run_wpu:
        jsr poison_out4
        lda #1
        sta PARAM_MODE
        jsr bench_entry
        jsr cmp4ok
crc_cmp_done:

        PSTR str_crc32
        lda SIZE_STR
        sta STRPTR
        lda SIZE_STR+1
        sta STRPTR+1
        jsr print_str
        PSTR str_sw
        lda #<SAVE_SW
        sta PTR4
        lda #>SAVE_SW
        sta PTR4+1
        jsr print_hex4_ptr
        PSTR str_out
        lda #<OUT
        sta PTR4
        lda #>OUT
        sta PTR4+1
        jsr print_hex4_ptr
        PSTR str_ok
        lda OK_FLAG
        jsr print_digit
        PSTR str_src
        lda FLAGS
        and #$02
        beq crc_src_sw
        lda #$57                ; 'W'
        bra crc_src_emit
crc_src_sw:
        lda #$53                ; 'S'
crc_src_emit:
        jsr putc
        jsr print_cr
        lda OK_FLAG
        bne crc_ok
        stz PASS_FLAG
crc_ok:

        ; ---- SHA256 ----
        lda #2
        sta PARAM_OP
        stz PARAM_MODE
        jsr bench_entry
        jsr save_sw32
        lda FLAGS
        and #$01
        bne sha_run_wpu
        jsr restore_sw32
        lda #1
        sta OK_FLAG
        bra sha_cmp_done
sha_run_wpu:
        jsr poison_out32
        lda #1
        sta PARAM_MODE
        jsr bench_entry
        jsr cmp32ok
sha_cmp_done:

        PSTR str_sha256
        lda SIZE_STR
        sta STRPTR
        lda SIZE_STR+1
        sta STRPTR+1
        jsr print_str
        PSTR str_sw
        lda #<SAVE_SW
        sta PTR4
        lda #>SAVE_SW
        sta PTR4+1
        jsr print_hex4_ptr
        PSTR str_out
        lda #<OUT
        sta PTR4
        lda #>OUT
        sta PTR4+1
        jsr print_hex4_ptr
        PSTR str_ok
        lda OK_FLAG
        jsr print_digit
        PSTR str_src
        lda FLAGS
        and #$02
        beq sha_src_sw
        lda #$57                ; 'W'
        bra sha_src_emit
sha_src_sw:
        lda #$53                ; 'S'
sha_src_emit:
        jsr putc
        jsr print_cr
        lda OK_FLAG
        bne sha_ok
        stz PASS_FLAG
sha_ok:
        rts

save_sw4:
        ldy #0
save_sw4_loop:
        lda OUT,Y
        sta SAVE_SW,Y
        iny
        cpy #4
        bne save_sw4_loop
        rts

save_sw32:
        ldy #0
save_sw32_loop:
        lda OUT,Y
        sta SAVE_SW,Y
        iny
        cpy #32
        bne save_sw32_loop
        rts

restore_sw4:
        ldy #0
restore_sw4_loop:
        lda SAVE_SW,Y
        sta OUT,Y
        iny
        cpy #4
        bne restore_sw4_loop
        rts

restore_sw32:
        ldy #0
restore_sw32_loop:
        lda SAVE_SW,Y
        sta OUT,Y
        iny
        cpy #32
        bne restore_sw32_loop
        rts

; Poison OUT with the complement of the software digest before mode-1 runs.
poison_out4:
        ldy #0
poison_out4_loop:
        lda SAVE_SW,Y
        eor #$FF
        sta OUT,Y
        iny
        cpy #4
        bne poison_out4_loop
        rts

poison_out32:
        ldy #0
poison_out32_loop:
        lda SAVE_SW,Y
        eor #$FF
        sta OUT,Y
        iny
        cpy #32
        bne poison_out32_loop
        rts

cmp4ok:
        lda FLAGS
        and #$04
        bne cmp4_bad
        lda ERRCODE
        bne cmp4_bad
        ldy #0
cmp4_loop:
        lda OUT,Y
        cmp SAVE_SW,Y
        bne cmp4_bad
        iny
        cpy #4
        bne cmp4_loop
        lda #1
        sta OK_FLAG
        rts
cmp4_bad:
        lda #0
        sta OK_FLAG
        rts

cmp32ok:
        lda FLAGS
        and #$04
        bne cmp32_bad
        lda ERRCODE
        bne cmp32_bad
        ldy #0
cmp32_loop:
        lda OUT,Y
        cmp SAVE_SW,Y
        bne cmp32_bad
        iny
        cpy #32
        bne cmp32_loop
        lda #1
        sta OK_FLAG
        rts
cmp32_bad:
        lda #0
        sta OK_FLAG
        rts

; ==========================================================================
; Benchtop computation entry.  Params: $00 OP, $01 mode, $02/$03 len LE16.
; ==========================================================================
        .segment "CODE"
bench_entry:
seg_ctrl1_start:
        stz FLAGS
        stz STATUS_LAST
        stz ERRCODE
        stz PROBE_OK
        stz PROBE_CAPS

        ; Auto-probe Slot-1 armed WPU: $C090..$C093 == 57 50 01 0F.
        lda S1_ID0
        cmp #$57
        bne probe_fail
        lda S1_ID1
        cmp #$50
        bne probe_fail
        lda S1_SLOT
        cmp #$01
        bne probe_fail
        lda S1_CAPS
        sta PROBE_CAPS
        cmp #$1F
        bne probe_fail
        lda #1
        sta PROBE_OK
        lda FLAGS
        ora #$01
        sta FLAGS
        bra probe_done
probe_fail:
        lda S1_CAPS
        sta PROBE_CAPS
probe_done:

        ; Both paths use BUF $5000 and the staged length.
        lda #<BUF
        sta PTR_LO
        lda #>BUF
        sta PTR_HI
        lda PARAM_LENLO
        sta INLEN_LO
        lda PARAM_LENHI
        sta INLEN_HI

        lda PARAM_MODE
        cmp #1
        beq ctrl1_mode_auto
        jmp be_sw_path
ctrl1_mode_auto:
        lda PROBE_OK
        bne ctrl1_use_wpu
        jmp be_sw_path
ctrl1_use_wpu:
        lda FLAGS
        ora #$02                ; bit1: WPU actually used
        sta FLAGS
        lda #$01                ; CTRL.RESET: drop stale staged/BUSY/DONE state
        sta S1_CTRL
seg_ctrl1_end:

; ---- unrolled page feed (seg_feed) ---------------------------------------
seg_feed_start:
        ldy #0
        lda INLEN_HI
        sta SCRATCH0            ; full 256-byte page count
        bne feed_page_loop
        jmp feed_tail
feed_page_loop:
        .repeat 256
        lda (PTR_LO),Y
        sta S1_FIFO
        iny
        .endrep
        inc PTR_HI
        dec SCRATCH0
        beq feed_pages_done
        jmp feed_page_loop
feed_pages_done:
        jmp feed_tail
feed_tail:
        lda INLEN_LO
        bne feed_tail_nonzero
        jmp feed_done
feed_tail_nonzero:
        cmp #64
        beq feed_tail_64
        jmp feed_tail_generic
feed_tail_64:
        .repeat 64
        lda (PTR_LO),Y
        sta S1_FIFO
        iny
        .endrep
        jmp feed_done
feed_tail_generic:
        sta SCRATCH1
feed_generic_loop:
        lda (PTR_LO),Y
        sta S1_FIFO
        iny
        dec SCRATCH1
        bne feed_generic_loop
feed_done:
seg_feed_end:

; ---- control writes (seg_ctrl) --------------------------------------------
seg_ctrl_start:
        lda PARAM_OP
        sta S1_OP
        lda INLEN_LO
        sta S1_LENLO
        lda INLEN_HI
        sta S1_LENHI
        lda #$80
        sta S1_CTRL
seg_ctrl_end:

; ---- bounded poll (seg_poll) ----------------------------------------------
seg_poll_start:
        ldx #0
poll_loop:
        lda S1_STATUS
        sta STATUS_LAST
        bit #$A0                ; DONE or ERR?
        bne poll_exit
        dex
        bne poll_loop
        lda #$02
        sta ERRCODE
        lda FLAGS
        ora #$04
        sta FLAGS
        bra poll_done
poll_exit:
        and #$20                ; ERR?
        beq poll_done
        lda #$01
        sta ERRCODE
        lda FLAGS
        ora #$04
        sta FLAGS
poll_done:
        lda ERRCODE
        bne poll_error_exit
seg_poll_end:

; ---- drain OUT_LEN bytes from FIFO (seg_drain) ---------------------------
seg_drain_start:
        lda S1_OUTLEN
        sta SCRATCH0
        lda S1_OUTLENHI
        sta SCRATCH1
        lda SCRATCH1
        bne drain_badlen
        lda PARAM_OP
        cmp #1
        bne drain_expect_sha
        lda SCRATCH0
        cmp #4
        bne drain_badlen
        bra drain_len_ok
drain_expect_sha:
        lda SCRATCH0
        cmp #32
        bne drain_badlen
drain_len_ok:
        ldy #0
        lda SCRATCH0
        beq drain_badlen
drain_loop:
        lda S1_FIFO
        sta OUT,Y
        iny
        dec SCRATCH0
        bne drain_loop
        bra drain_done
drain_badlen:
        lda #$03
        sta ERRCODE
        lda FLAGS
        ora #$04
        sta FLAGS
        lda #$01                ; CTRL.RESET: clear failed completion/output state
        sta S1_CTRL
drain_done:
        jmp bench_done
seg_drain_end:

poll_error_exit:
        lda #$01                ; CTRL.RESET: abort/clear timeout or STATUS.ERR
        sta S1_CTRL
        jmp bench_done

; ---- stock 65C02 software fallback ---------------------------------------
be_sw_path:
        lda PARAM_OP
        cmp #1
        beq be_sw_crc
        jsr sw_sha256
        jmp bench_done
be_sw_crc:
        jsr sw_crc32
bench_done:
        rts

; ==========================================================================
; Software CRC-32 (IEEE reflected, table-driven, state in CRC_STATE..+3).
; ==========================================================================
sw_crc32:
        lda #$FF
        sta CRC_STATE
        sta CRC_STATE+1
        sta CRC_STATE+2
        sta CRC_STATE+3
        ldy #0
        lda INLEN_HI
        beq crc_tail
        sta SCRATCH0
crc_page_loop:
        jsr crc_byte_loop
        inc PTR_HI
        dec SCRATCH0
        bne crc_page_loop
crc_tail:
        lda INLEN_LO
        beq crc_done
        sta SCRATCH1
crc_tail_loop:
        lda (PTR_LO),Y
        eor CRC_STATE
        tax
        lda CRC_STATE+1
        sta CRC_STATE
        lda CRC_STATE+2
        sta CRC_STATE+1
        lda CRC_STATE+3
        sta CRC_STATE+2
        stz CRC_STATE+3
        lda crc_tab0,X
        eor CRC_STATE
        sta CRC_STATE
        lda crc_tab1,X
        eor CRC_STATE+1
        sta CRC_STATE+1
        lda crc_tab2,X
        eor CRC_STATE+2
        sta CRC_STATE+2
        lda crc_tab3,X
        sta CRC_STATE+3
        iny
        dec SCRATCH1
        bne crc_tail_loop
crc_done:
        lda CRC_STATE
        eor #$FF
        sta OUT+0
        lda CRC_STATE+1
        eor #$FF
        sta OUT+1
        lda CRC_STATE+2
        eor #$FF
        sta OUT+2
        lda CRC_STATE+3
        eor #$FF
        sta OUT+3
        rts

; One 256-byte page at (PTR_LO),Y with Y=0 on entry and exit.
crc_byte_loop:
crc_byte_next:
        lda (PTR_LO),Y
        eor CRC_STATE
        tax
        lda CRC_STATE+1
        sta CRC_STATE
        lda CRC_STATE+2
        sta CRC_STATE+1
        lda CRC_STATE+3
        sta CRC_STATE+2
        stz CRC_STATE+3
        lda crc_tab0,X
        eor CRC_STATE
        sta CRC_STATE
        lda crc_tab1,X
        eor CRC_STATE+1
        sta CRC_STATE+1
        lda crc_tab2,X
        eor CRC_STATE+2
        sta CRC_STATE+2
        lda crc_tab3,X
        sta CRC_STATE+3
        iny
        bne crc_byte_next
        rts

; ==========================================================================
; 32-bit big-endian helper routines.  Pointers in SRC/DST, count in SHCNT.
; ==========================================================================
mem_copy32:
        ldy #0
mc_loop:
        lda (SRC),Y
        sta (DST),Y
        iny
        cpy #4
        bne mc_loop
        rts

mem_xor32:
        ldy #0
mx_loop:
        lda (DST),Y
        eor (SRC),Y
        sta (DST),Y
        iny
        cpy #4
        bne mx_loop
        rts

mem_and32:
        ldy #0
ma_loop:
        lda (DST),Y
        and (SRC),Y
        sta (DST),Y
        iny
        cpy #4
        bne ma_loop
        rts

mem_add32:
        ldy #3
        clc
madd_loop:
        lda (DST),Y
        adc (SRC),Y
        sta (DST),Y
        dey
        bpl madd_loop
        rts

; dst = rotr32(src, SHCNT) for 0 <= SHCNT <= 31.
mem_rotr32:
        ldy #0
        lda (SRC),Y
        sta IN4+0
        iny
        lda (SRC),Y
        sta IN4+1
        iny
        lda (SRC),Y
        sta IN4+2
        iny
        lda (SRC),Y
        sta IN4+3

        lda SHCNT
        cmp #8
        bcc rot_q0
        cmp #16
        bcc rot_q1
        cmp #24
        bcc rot_q2
        ; q = 3: [b1,b2,b3,b0]
        lda IN4+1
        sta ROT+0
        lda IN4+2
        sta ROT+1
        lda IN4+3
        sta ROT+2
        lda IN4+0
        sta ROT+3
        bra rot_byte_done
rot_q0:
        lda IN4+0
        sta ROT+0
        lda IN4+1
        sta ROT+1
        lda IN4+2
        sta ROT+2
        lda IN4+3
        sta ROT+3
        bra rot_byte_done
rot_q1:
        ; q = 1: [b3,b0,b1,b2]
        lda IN4+3
        sta ROT+0
        lda IN4+0
        sta ROT+1
        lda IN4+1
        sta ROT+2
        lda IN4+2
        sta ROT+3
        bra rot_byte_done
rot_q2:
        ; q = 2: [b2,b3,b0,b1]
        lda IN4+2
        sta ROT+0
        lda IN4+3
        sta ROT+1
        lda IN4+0
        sta ROT+2
        lda IN4+1
        sta ROT+3
rot_byte_done:
        lda SHCNT
        and #$07
        beq rot_store
        tax
rot_bit_loop:
        lsr ROT+0
        ror ROT+1
        ror ROT+2
        ror ROT+3
        bcc rot_no_wrap
        lda ROT+0
        ora #$80
        sta ROT+0
rot_no_wrap:
        dex
        bne rot_bit_loop
rot_store:
        ldy #0
        lda ROT+0
        sta (DST),Y
        iny
        lda ROT+1
        sta (DST),Y
        iny
        lda ROT+2
        sta (DST),Y
        iny
        lda ROT+3
        sta (DST),Y
        rts

; dst = src >> SHCNT (logical, 0 <= SHCNT <= 31).
mem_shr32:
        ldy #0
        lda (SRC),Y
        sta SHIFT_TMP+0
        iny
        lda (SRC),Y
        sta SHIFT_TMP+1
        iny
        lda (SRC),Y
        sta SHIFT_TMP+2
        iny
        lda (SRC),Y
        sta SHIFT_TMP+3
        lda SHCNT
        beq shr_store
        tax
shr_bit_loop:
        lsr SHIFT_TMP+0
        ror SHIFT_TMP+1
        ror SHIFT_TMP+2
        ror SHIFT_TMP+3
        dex
        bne shr_bit_loop
shr_store:
        ldy #0
        lda SHIFT_TMP+0
        sta (DST),Y
        iny
        lda SHIFT_TMP+1
        sta (DST),Y
        iny
        lda SHIFT_TMP+2
        sta (DST),Y
        iny
        lda SHIFT_TMP+3
        sta (DST),Y
        rts

; ==========================================================================
; Software SHA-256 (FIPS 180-4) over PTR/INLEN, digest big-endian at OUT.
; ==========================================================================
sw_sha256:
        ldx #0
sha_iv_loop:
        lda sha_iv,X
        sta SHA_H,X
        inx
        cpx #32
        bne sha_iv_loop

        lda PTR_LO
        sta BLKPTR_LO
        lda PTR_HI
        sta BLKPTR_HI
        lda INLEN_LO
        sta ORIG_LO
        sta REM_LO
        lda INLEN_HI
        sta ORIG_HI
        sta REM_HI

sha_full_loop:
        lda REM_HI
        bne sha_have_block
        lda REM_LO
        cmp #64
        bcc sha_full_done
sha_have_block:
        jsr sha_block
        lda BLKPTR_LO
        clc
        adc #64
        sta BLKPTR_LO
        lda BLKPTR_HI
        adc #0
        sta BLKPTR_HI
        lda REM_LO
        sec
        sbc #64
        sta REM_LO
        lda REM_HI
        sbc #0
        sta REM_HI
        bra sha_full_loop
sha_full_done:
        ; Zero 128-byte tail buffer.
        ldy #0
        lda #0
sha_zero_tail:
        sta SHA_TAIL,Y
        iny
        cpy #128
        bne sha_zero_tail

        ; Copy REM (0..63) bytes from current input pointer.
        ldy #0
        lda REM_LO
        beq sha_tail_copied
sha_copy_rem:
        lda (BLKPTR_LO),Y
        sta SHA_TAIL,Y
        iny
        cpy REM_LO
        bne sha_copy_rem
sha_tail_copied:
        ldy REM_LO
        lda #$80
        sta SHA_TAIL,Y

        ; bits = orig_len * 8, 16-bit enough for <=4096 bytes.
        lda ORIG_LO
        asl a
        sta BITS_LO
        lda ORIG_HI
        rol a
        sta BITS_HI
        asl BITS_LO
        rol BITS_HI
        asl BITS_LO
        rol BITS_HI

        lda REM_LO
        cmp #56
        bcs sha_two_tail

        ; One pad block: 64-bit length occupies bytes 56..63; low four
        ; bytes are [0,0,BITS_HI,BITS_LO] at 60..63.
        stz SHA_TAIL+60
        stz SHA_TAIL+61
        lda BITS_HI
        sta SHA_TAIL+62
        lda BITS_LO
        sta SHA_TAIL+63
        SET_PTR BLKPTR_LO, SHA_TAIL
        jsr sha_block
        jmp sha_output

sha_two_tail:
        ; Second pad block at SHA_TAIL+64; length at +120..+127.
        stz SHA_TAIL+124
        stz SHA_TAIL+125
        lda BITS_HI
        sta SHA_TAIL+126
        lda BITS_LO
        sta SHA_TAIL+127
        SET_PTR BLKPTR_LO, SHA_TAIL
        jsr sha_block
        SET_PTR BLKPTR_LO, SHA_TAIL+64
        jsr sha_block

sha_output:
        ldy #0
sha_out_loop:
        lda SHA_H,Y
        sta OUT,Y
        iny
        cpy #32
        bne sha_out_loop
        rts

; Compress one 64-byte block at (BLKPTR), update SHA_H.
sha_block:
        ldy #0
sha_copy_block:
        lda (BLKPTR_LO),Y
        sta SHA_W,Y
        iny
        cpy #64
        bne sha_copy_block
        jsr sha_extend
        COPY32 SHA_H+0, VA
        COPY32 SHA_H+4, VB
        COPY32 SHA_H+8, VC
        COPY32 SHA_H+12, VD
        COPY32 SHA_H+16, VE
        COPY32 SHA_H+20, VF
        COPY32 SHA_H+24, VG
        COPY32 SHA_H+28, VH
        SET_PTR PW, SHA_W
        SET_PTR PK, sha_k
        lda #64
        sta RND_CNT
sha_round_loop:
        jsr sha_round_step
        dec RND_CNT
        bne sha_round_loop
        ADD32 SHA_H+0, VA
        ADD32 SHA_H+4, VB
        ADD32 SHA_H+8, VC
        ADD32 SHA_H+12, VD
        ADD32 SHA_H+16, VE
        ADD32 SHA_H+20, VF
        ADD32 SHA_H+24, VG
        ADD32 SHA_H+28, VH
        rts

; Extend W[0..15] to W[16..63].
sha_extend:
        SET_PTR PI, SHA_W+64
        SET_PTR PI15, SHA_W+4
        SET_PTR PI2, SHA_W+56
        SET_PTR PI16, SHA_W
        SET_PTR PI7, SHA_W+36
        lda #48
        sta EXT_CNT
sha_ext_loop:
        ; s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3)
        ROTR_PTR PI15, TMP1, 7
        ROTR_PTR PI15, TMP2, 18
        XOR32 TMP1, TMP2
        SHR_PTR PI15, TMP2, 3
        XOR32 TMP1, TMP2
        ; s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19) ^ (w[i-2] >> 10)
        ROTR_PTR PI2, TMP3, 17
        ROTR_PTR PI2, TMP4, 19
        XOR32 TMP3, TMP4
        SHR_PTR PI2, TMP4, 10
        XOR32 TMP3, TMP4
        ; w[i] = w[i-16] + s0 + w[i-7] + s1
        SET_SRC_ZP PI16
        SET_DST_LABEL TMP2
        jsr mem_copy32
        ADD32 TMP2, TMP1
        SET_SRC_ZP PI7
        SET_DST_LABEL TMP4
        jsr mem_copy32
        ADD32 TMP2, TMP4
        ADD32 TMP2, TMP3
        SET_SRC_LABEL TMP2
        SET_DST_ZP PI
        jsr mem_copy32
        INC_PTR4 PI
        INC_PTR4 PI15
        INC_PTR4 PI2
        INC_PTR4 PI16
        INC_PTR4 PI7
        dec EXT_CNT
        beq sha_ext_done
        jmp sha_ext_loop
sha_ext_done:
        rts

; One SHA-256 compression round; PW/PK advance by 4.
sha_round_step:
        ; T1 = H
        COPY32 VH, T1
        ; S1(E) = rotr6 ^ rotr11 ^ rotr25
        ROTR VE, TMP1, 6
        ROTR VE, TMP2, 11
        XOR32 TMP1, TMP2
        ROTR VE, TMP2, 25
        XOR32 TMP1, TMP2
        ADD32 T1, TMP1
        ; Ch(E,F,G) = G ^ (E & (F ^ G))
        COPY32 VF, TMP2
        XOR32 TMP2, VG
        AND32 TMP2, VE
        XOR32 TMP2, VG
        ADD32 T1, TMP2
        ; T1 += K[i]
        SET_SRC_ZP PK
        SET_DST_LABEL TMP2
        jsr mem_copy32
        ADD32 T1, TMP2
        ; T1 += W[i]
        SET_SRC_ZP PW
        SET_DST_LABEL TMP2
        jsr mem_copy32
        ADD32 T1, TMP2
        ; S0(A) = rotr2 ^ rotr13 ^ rotr22 -> TMP2
        ROTR VA, TMP2, 2
        ROTR VA, TMP3, 13
        XOR32 TMP2, TMP3
        ROTR VA, TMP3, 22
        XOR32 TMP2, TMP3
        ; Maj(A,B,C) = (A & B) ^ (C & (A ^ B)) -> TMP4
        COPY32 VA, TMP3
        XOR32 TMP3, VB
        AND32 TMP3, VC
        COPY32 VA, TMP4
        AND32 TMP4, VB
        XOR32 TMP4, TMP3
        ADD32 TMP2, TMP4
        ; new E = D + T1; new A = T1 + T2
        COPY32 VD, TNE
        ADD32 TNE, T1
        COPY32 T1, TNA
        ADD32 TNA, TMP2
        ; shift variables: H=G, G=F, F=E, E=newE, D=C, C=B, B=A, A=newA
        COPY32 VG, VH
        COPY32 VF, VG
        COPY32 VE, VF
        COPY32 TNE, VE
        COPY32 VC, VD
        COPY32 VB, VC
        COPY32 VA, VB
        COPY32 TNA, VA
        INC_PTR4 PW
        INC_PTR4 PK
        rts

; ==========================================================================
; Printing helpers (COUT via $FDED; A2BENCH hooks CSW $36/$37, left alone).
; ==========================================================================
putc:
        jmp $FDED

print_cr:
        lda #$8D
        jmp putc

print_digit:
        clc
        adc #$30
        jmp putc

print_hex_byte:
        pha
        lsr a
        lsr a
        lsr a
        lsr a
        jsr print_hex_digit
        pla
        and #$0F
        jmp print_hex_digit

print_hex_digit:
        cmp #$0A
        bcc phd_num
        clc
        adc #$37
        bra phd_emit
phd_num:
        clc
        adc #$30
phd_emit:
        jmp putc

print_str:
        ldy #0
ps_loop:
        lda (STRPTR),Y
        beq ps_done
        jsr putc
        iny
        bne ps_loop
ps_done:
        rts

print_hex4_ptr:
        ldy #0
ph4_loop:
        lda (PTR4),Y
        jsr print_hex_byte
        iny
        cpy #4
        bne ph4_loop
        rts

; ==========================================================================
; Strings and tables
; ==========================================================================
str_hdr1:   .asciiz "wpu_slot1_bench probe="
str_hdr2:   .asciiz " caps="
str_crc32:  .asciiz "crc32 "
str_sha256: .asciiz "sha256 "
str_sw:     .asciiz " sw="
str_out:    .asciiz " out="
str_ok:     .asciiz " ok="
str_src:    .asciiz " src="
str_pass:   .asciiz "pass="
str_64:     .asciiz "64"
str_256:    .asciiz "256"
str_1024:   .asciiz "1024"
str_4096:   .asciiz "4096"

size_table:
        .byte $40, $00, <str_64,   >str_64
        .byte $00, $01, <str_256,  >str_256
        .byte $00, $04, <str_1024, >str_1024
        .byte $00, $10, <str_4096, >str_4096

        .include "wpu_slot1_bench_tables.inc"
