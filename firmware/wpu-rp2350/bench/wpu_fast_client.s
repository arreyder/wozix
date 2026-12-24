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
; Params host-seeded in zero page:
;   $00..$03 module id LE32, $10/$11 input length lo/hi
;   $18/$19 result FIFO length lo/hi
; Code copies input from $2000, writes mailbox START, polls STATUS once per
; loop (deterministic host bridge returns DONE synchronously), copies RESULT
; regs to $20..$23 and result FIFO bytes to $6000, then halts at `done`.
;
; The a2emu65 gate instruments all five labelled segments to attribute exact
; mailbox, burst-FIFO, polling, result-register and result-FIFO cycles.
        .setcpu "65C02"
        .setcpu "65C02"
        .segment "CODE"
src     = $12
dst     = $14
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
seg_mail_start:
        LDA #$00
        STA src
        LDA #$20
        STA src+1
        LDA #$00
        STA dst
        LDA #$60
        STA dst+1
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
seg_fifo_start:
        LDY #$00
        LDA $11
        BEQ fifo_tail
fifo_page_loop:
fifo_byte_loop:
        LDA (src),Y
        STA FIFO,Y
        INY
        BNE fifo_byte_loop
        INC src+1
        DEC $11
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
seg_poll_start:
poll_loop:
        LDA WPU+REG_STATUS
        BPL poll_loop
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
seg_resreg_end:
seg_resfifo_start:
        LDY #$00
        LDA $19
        BEQ out_tail
out_page_loop:
out_byte_loop:
        LDA FIFO,Y
        STA (dst),Y
        INY
        BNE out_byte_loop
        INC dst+1
        DEC $19
        BNE out_page_loop
out_tail:
        LDA $18
        BEQ out_done
out_tail_loop:
        LDA FIFO,Y
        STA (dst),Y
        INY
        CPY $18
        BNE out_tail_loop
out_done:
seg_resfifo_end:
done:   JMP done
