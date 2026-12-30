; A2-3585 (P1-HW-6-WPU-FAST-DATAPLANE-BREAKEVEN): minimal 65C02 client for
; the unframed fast data plane (host-emulated by a2wpuhil; zero card flashing).
;
; Register mailbox ($C0D0..$C0DF, slot 5 window):
;   +0 ID0='W'(0x57)  +1 ID1='F'(0x46)  +2 ABI lo=1  +3 ABI hi=0
;   +4 STATUS: bit7 DONE, bit6 BUSY, bit5 ERR, bits4..0 error code
;   +5 CTRL: bit7 START, bit1 CLEAR, bit0 RESET/ABORT (read last CTRL)
;   +6 IN_LEN lo      +7 IN_LEN hi (u16 LE payload length)
;   +8 MODULE_ID b0   +9 b1  +A b2  +B b3 (u32 LE)
;   +C RESULT b0      +D b1  +E b2  +F b3 (u32 LE)
; Burst FIFO window: slot-5 page $C500..$C5FF.  Writes at $C500,Y append input
; bytes in order; reads pop result bytes in order.  The 256-byte Y page is a
; streaming burst port, so no per-byte framing/CRC/TXFREE polling is needed.
;
; Protocol order (matches FastPlane): stream ALL input bytes into the burst
; FIFO first, then write MODULE_ID/IN_LEN and CTRL.START, then poll STATUS.
; Issuing START before the FIFO is staged fails ERR|LENGTH (0x22) and never
; executes the job.
;
; Params host-seeded in zero page:
;   $00..$03 module id LE32, $10/$11 input length lo/hi
; The client derives the result-FIFO drain length itself from RESULT/module:
;   CRC-32 / Adler-32: 0 bytes (scalar result only)
;   SHA-256 (0x53):    32-byte digest (fixed)
;   RLE 0xA261/0xA262: RESULT low 16 bits = output byte count
; Internal scratch: $12/$13 src, $14/$15 dst, $16 FIFO page count,
; $18/$19 derived result length, $20..$23 scalar result, $24 STATUS copy,
; $25 error/timeout flag (0 ok, 1 ERR status, 2 poll-bound timeout).
;
; Poll loop exits on DONE or ERR and is bounded to 256 iterations (X counter),
; so an error or dead device never hangs the guest.  On success result bytes
; are copied to $6000; the a2emu65 device-model gate labels all five segments
; to attribute mailbox, burst-FIFO, polling, result-register and result-FIFO
; cycles.
        .setcpu "65C02"
        .segment "CODE"
src     = $12
dst     = $14
pages   = $16
out_lo  = $18
out_hi  = $19
WPU     = $C0D0
FIFO    = $C500
REG_STATUS = 4
REG_CTRL   = 5
REG_LEN    = 6
REG_MOD    = 8
REG_RES    = 12
        .export start, done, seg_mail_start, seg_mail_end, seg_fifo_start, seg_fifo_end
        .export seg_poll_start, seg_poll_end, seg_resreg_start, seg_resreg_end
        .export seg_resfifo_start, seg_resfifo_end
start:
seg_fifo_start:
        LDA #$00
        STA src
        LDA #$20
        STA src+1
        LDA #$00
        STA dst
        LDA #$60
        STA dst+1
        STZ $25
        LDA $11
        STA pages
        LDY #$00
        LDA pages
        BEQ fifo_tail
fifo_page_loop:
fifo_byte_loop:
        LDA (src),Y
        STA FIFO,Y
        INY
        BNE fifo_byte_loop
        INC src+1
        DEC pages
        BNE fifo_page_loop
fifo_tail:
        LDA $10
        BEQ fifo_done
fifo_tail_loop:
        LDA (src),Y
        STA FIFO,Y
        INY
        CPY $10
        BNE fifo_tail_loop
fifo_done:
seg_fifo_end:
seg_mail_start:
        LDA $00
        STA WPU+REG_MOD+0
        LDA $01
        STA WPU+REG_MOD+1
        LDA $02
        STA WPU+REG_MOD+2
        LDA $03
        STA WPU+REG_MOD+3
        LDA $10
        STA WPU+REG_LEN+0
        LDA $11
        STA WPU+REG_LEN+1
        LDA #$80
        STA WPU+REG_CTRL
seg_mail_end:
seg_poll_start:
        LDX #$00
poll_loop:
        LDA WPU+REG_STATUS
        STA $24
        BIT #$A0
        BNE poll_exit
        INX
        BNE poll_loop
        LDA #$FF
        STA $24
        LDA #$02
        STA $25
        BRA done
poll_exit:
        AND #$20
        BEQ poll_ok
        LDA #$01
        STA $25
        BRA done
poll_ok:
seg_poll_end:
seg_resreg_start:
        LDA WPU+REG_RES+0
        STA $20
        LDA WPU+REG_RES+1
        STA $21
        LDA WPU+REG_RES+2
        STA $22
        LDA WPU+REG_RES+3
        STA $23
        LDA $00
        CMP #$53
        BNE not_sha
        LDA $01
        ORA $02
        ORA $03
        BNE out_zero
        LDA #$20
        STA out_lo
        STZ out_hi
        BRA out_ready
not_sha:
        LDA $01
        CMP #$A2
        BNE out_zero
        LDA $02
        ORA $03
        BNE out_zero
        LDA $00
        CMP #$61
        BEQ rle_len
        CMP #$62
        BNE out_zero
rle_len:
        LDA $20
        STA out_lo
        LDA $21
        STA out_hi
        BRA out_ready
out_zero:
        STZ out_lo
        STZ out_hi
out_ready:
seg_resreg_end:
seg_resfifo_start:
        LDY #$00
        LDA out_hi
        BEQ out_tail
out_page_loop:
out_byte_loop:
        LDA FIFO,Y
        STA (dst),Y
        INY
        BNE out_byte_loop
        INC dst+1
        DEC out_hi
        BNE out_page_loop
out_tail:
        LDA out_lo
        BEQ out_done
out_tail_loop:
        LDA FIFO,Y
        STA (dst),Y
        INY
        CPY out_lo
        BNE out_tail_loop
out_done:
seg_resfifo_end:
done:   JMP done
