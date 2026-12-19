; proactive_sdk_start.s -- bare-metal entry/exit for the A2-1868 SDK
; guest image.  _start calls run() and parks in a self-loop that both
; the vrEmu6502 harness and a2emu65 can detect (--max-cycles).
        .section .text.start,"ax",@progbits
        .global _start
_start:
        sei                     ; no interrupts in the bare image
        cld
        ldx     #$fd            ; hardware stack like the bench prologue
        txs
        jsr     run
        jmp     sdk_halt

        .section .halt,"ax",@progbits
        .global sdk_halt
sdk_halt:
        jmp     sdk_halt
