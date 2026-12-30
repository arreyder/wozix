; HELLO.ASM -- handwritten 65C02 ProDOS 8 system program.
; Prints a banner via the monitor COUT hook, fills the test mailbox, waits
; for a key, then quits to ProDOS through the MLI.

        .setcpu "65SC02"   ; base CMOS: no Rockwell bit ops, no WAI/STP (NCR/GTE enhancement-kit 65C02s lack them)
        .include "../common/a2.inc"

        .segment "CODE"
start:  jsr HOME
        ldx #0
@msg:   lda msg,x
        beq @done
        ora #$80
        jsr COUT
        inx
        bra @msg
@done:
        ; mailbox: "A2LB", state=done, fails=0, tool=asm, payload="HELLO"
        ldx #0
@mb:    lda mbdata,x
        sta MBOX,x
        inx
        cpx #mbdata_len
        bne @mb

        sta KBDSTRB
@wait:  lda KBD
        bpl @wait
        sta KBDSTRB
        jsr MLI
        .byte MLI_QUIT
        .addr quitparm
        brk                     ; QUIT does not return

        .segment "RODATA"
msg:    .byte "HELLO FROM HANDWRITTEN 65C02", $0D
        .byte "APPLE2-LAB ASM TOOLCHAIN: CA65", $0D, 0
mbdata: .byte "A2LB", 2, 0, 0, 1, "HELLO"
mbdata_len = * - mbdata
quitparm:
        .byte 4, 0
        .word 0
        .byte 0
        .word 0
