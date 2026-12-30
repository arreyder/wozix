; Shared helpers for handwritten ProDOS SYS test programs.
; Caller defines `mbdata` / `mbdata_len` (mailbox payload).

; mbox_done: copy `mbdata` (mbdata_len bytes) to the test mailbox.
mbox_done:
        ldx #0
@l:     lda mbdata,x
        sta MBOX,x
        inx
        cpx #mbdata_len
        bne @l
        rts

; wait_quit: wait for a key, then ProDOS MLI QUIT.
wait_quit:
        sta KBDSTRB
@w:     lda KBD
        bpl @w
        sta KBDSTRB
        jsr MLI
        .byte MLI_QUIT
        .addr @qp
        brk
@qp:    .byte 4, 0
        .word 0
        .byte 0
        .word 0
