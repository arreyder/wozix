; proactive_sdk_start.s -- bare-metal entry/exit for the A2-1868 SDK
; guest image.  _start calls run() and parks in a self-loop that both
; the vrEmu6502 harness and a2emu65 can detect (--max-cycles).
;
; A2-1893: with no crt0 in the image, nothing initialized the soft-stack
; pointer (rc0/rc1).  It began as whatever RAM held (observed $615A in
; the model's initialized RAM, indeterminate on real hardware), and the
; generated frame math then kept it wherever that residue landed -- for
; the trace image, inside the armed $4000-$7FFF window, so every stack
; write was observed and corrupted the decoded stream.
;
; libinit-stack.a's __do_init_stack is only the 8-byte constant-set
; fragment the LLVM-MOS crt inlines at startup: it has no rts, so a
; direct jsr falls through into .noinit (wild jump).  Set the pair from
; the linked __stack symbol here instead.
        .section .text.start,"ax",@progbits
        .global _start
_start:
        sei                     ; no interrupts in the bare image
        cld
        ldx     #$fd            ; hardware stack like the bench prologue
        txs
        lda     #<__stack       ; rc0/rc1 = soft-stack pointer
        sta     __rc0
        lda     #>__stack
        sta     __rc1
        jsr     run
        jmp     sdk_halt

        .section .halt,"ax",@progbits
        .global sdk_halt
sdk_halt:
        jmp     sdk_halt
