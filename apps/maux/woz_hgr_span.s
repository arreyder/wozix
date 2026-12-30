; woz_hgr_span.s -- 65C02 dirty-span apply into HGR (A2-4249, gh#118/#99/#110).
; ca65, .setcpu 65C02. Bench/entry program loaded at $0800 by
; scripts/bench-dirty-spans-65c02.py under a2emu65; also usable as the
; maux consumer body (entry points apply_ram / apply_fifo, stream format
; in woz_hgr_span.h).
;
; Param block (bench harness, $7000): [0]=mode [1]=nspans lo [2]=nspans hi
;   [3]=page hi ($20 = $2000 page, $40 = $4000 page)
; Modes: 0 = RAM stream at $9000 (srcp=$9000)   1 = FIFO stand-in at $B000
;        3 = full-frame copy $9000 -> HGR page (8192 B, comparison, no spans)
; RAM stream: spans {row_lo,row_hi,byte_off,len,payload...} back to back.
; FIFO stream: same bytes, read via lda $B000,x (page-aligned a2emu65
;   stand-in; X = stream index, bench chunks streams to <240 B per emu run
;   and resumes X=0/base $B000 so X never wraps or crosses a page). The
;   inx step is stand-in-only (+2 cycles per byte); real Slot-1 hardware
;   reads one DATA register ($C090-$C09F window, e.g. $C096) per byte with
;   no inx, so hardware-adjusted cycles = measured - 2*(4*nspans+payload).
; Exit: jmp $0780 (a2emu65 halt-pc). ZP: F0 srcp F2 dstp F4 cnt F6 len
;   F7 byte_off F8 row F9 page_hi.
; ABI: standalone bench/consumer body loaded at $0800. Clobbers A, X, Y
;   and ZP $F0-$FA; callers embedding this in maux must save/restore or
;   reserve those bytes (no C runtime state is assumed or preserved).
; Preconditions per span (enforced by woz_hgr_apply_ref / the RP2350
;   producer, not re-checked in this bounded bench loop): row < 192,
;   byte_off < 40, 1 <= len, byte_off + len <= 40. The FIFO path uses
;   lda $B000,x only as a page-aligned a2emu65 stand-in for repeated
;   reads of a Slot-1 DATA register ($C090-$C09F, e.g. $C096); inx is
;   stand-in overhead and is reported separately as hardware-adjusted.
; Page select is clamped to $20/$40 ($2000/$4000 HGR pages): only $40
;   selects page 2; every other value selects page 1 ($20).

        .setcpu "65C02"
        .org $0800

SRCP    = $F0
DSTP    = $F2
CNT     = $F4
LEN     = $F6
OFF     = $F7
ROW     = $F8
PAGEHI  = $F9
PAR     = $7000
FIFO    = $B000

        .export start, apply_ram, apply_fifo

start:
        lda PAR+3
        cmp #$40
        beq @p2
        lda #$20
@p2:    sta PAGEHI
        lda PAR+1
        sta CNT
        lda PAR+2
        sta CNT+1
        lda PAR
        cmp #1
        bne @notfifo
        jmp fifo_main
@notfifo:
        cmp #3
        beq full_main
        jmp apply_ram

; ---- full-frame copy (comparison mode 3): $9000 -> page, 8192 bytes ----
full_main:
        lda #$00
        sta SRCP
        lda #$90
        sta SRCP+1
        stz DSTP
        lda PAGEHI
        sta DSTP+1
        lda #32
        sta $FA                 ; pages remaining
full_page:
        ldy #0
full_byte:
        lda (SRCP),y
        sta (DSTP),y
        iny
        bne full_byte
        inc SRCP+1
        inc DSTP+1
        dec $FA
        bne full_page
        jmp $0780

; ---- RAM mode -------------------------------------------------------------
apply_ram:
        lda #<$9000
        sta SRCP
        lda #>$9000
        sta SRCP+1
ram_loop:
        lda CNT
        ora CNT+1
        beq ram_done
        sec
        lda CNT
        sbc #1
        sta CNT
        lda CNT+1
        sbc #0
        sta CNT+1
        ldy #0
        lda (SRCP),y            ; row_lo
        sta ROW
        iny
        lda (SRCP),y            ; row_hi (0 for y<256; consumed)
        iny
        lda (SRCP),y            ; byte_off
        sta OFF
        iny
        lda (SRCP),y            ; len
        sta LEN
        lda SRCP                ; srcp += 4 (header)
        clc
        adc #4
        sta SRCP
        bcc @dst
        inc SRCP+1
@dst:   ldy ROW
        lda hgrrow_lo,y
        sta DSTP
        lda hgrrow_hi,y
        ora PAGEHI
        sta DSTP+1
        lda DSTP
        clc
        adc OFF
        sta DSTP
        bcc @copy0
        inc DSTP+1
@copy0: ldy #0
ram_copy:
        lda (SRCP),y
        sta (DSTP),y
        iny
        cpy LEN
        bne ram_copy
        lda SRCP                ; srcp += len (payload)
        clc
        adc LEN
        sta SRCP
        bcc ram_loop
        inc SRCP+1
        jmp ram_loop
ram_done:
        jmp $0780

; ---- FIFO mode: stream at $B000, X = stream index (stand-in + inx) --------
apply_fifo:
fifo_main:
        ldx #0
fifo_loop:
        lda CNT
        ora CNT+1
        beq fifo_done
        sec
        lda CNT
        sbc #1
        sta CNT
        lda CNT+1
        sbc #0
        sta CNT+1
        lda FIFO,x              ; row_lo
        sta ROW
        inx
        lda FIFO,x              ; row_hi (consumed)
        inx
        lda FIFO,x              ; byte_off
        sta OFF
        inx
        lda FIFO,x              ; len
        sta LEN
        inx
        ldy ROW
        lda hgrrow_lo,y
        sta DSTP
        lda hgrrow_hi,y
        ora PAGEHI
        sta DSTP+1
        lda DSTP
        clc
        adc OFF
        sta DSTP
        bcc @copy0
        inc DSTP+1
@copy0: ldy #0
fifo_copy:
        lda FIFO,x
        sta (DSTP),y
        inx
        iny
        cpy LEN
        bne fifo_copy
        jmp fifo_loop
fifo_done:
        jmp $0780

        .include "hgrrow_lut.inc"
