; TEXT80 -- enable the enhanced IIe's built-in 80-column firmware and print
; an 80-column ruler. Exercises 80VID + aux text memory (RAMWorks on the
; target; MAME rw3/ext80).

        .setcpu "65SC02"   ; base CMOS: no Rockwell bit ops, no WAI/STP (NCR/GTE enhancement-kit 65C02s lack them)
        .include "../common/a2.inc"

        .segment "CODE"
start:  jsr C3ENTRY             ; same as PR#3: init 80-col firmware, hook CSW
        jsr HOME
        ldy #8                  ; 8 x "0123456789" = one 80-column row
@r:     ldx #0
@d:     lda digits,x
        jsr COUT
        inx
        cpx #10
        bne @d
        dey
        bne @r
        ldx #0
@m:     lda msg,x
        beq @e
        ora #$80
        jsr COUT
        inx
        bra @m
@e:     jsr mbox_done
        jmp wait_quit

        .include "../common/progutil.inc"

        .segment "RODATA"
digits: .byte $B0,$B1,$B2,$B3,$B4,$B5,$B6,$B7,$B8,$B9
msg:    .byte "80-COLUMN TEXT VIA $C300 FIRMWARE: lower case ok", $0D
        .byte "APPLE2-LAB TEXT80 (CA65)", $0D, 0
mbdata: .byte "A2LB", 2, 0, 0, 1, "TEXT80"
mbdata_len = * - mbdata
