; bulkio_edge.s -- A2-4066 (from A2-4063): a2emu65 driver for the bulk copy
; engine with host-chosen pointers, entry LC bank and a post-call state
; capture. Run by scripts/host-tests.d/test-a2-4066-bulkio-island-copy.py.
; $10 len lo, $11 len hi, $12 kind (0..3), $16/$17 aux ptr, $18/$19 main ptr
; $13 entry bank select: 0 = bank 2 ($C083), 1 = bank 1 ($C08B)
; out: $14=$A5, $1A=$C011, $1B=$C013, $1C=$C014, $1D=P, $1E=$C016
        .setcpu "65C02"
        .include "kbind.inc"
K_CPY_PROC = $F7
K_CPY_MAIN = $F9
K_CPY_LEN  = $FB
        .segment "CODE"
start:  sei
        ldx #$FF
        txs
        stz $14
        lda #59
        sta $52
        sta K_CURBANK
        sta $C073
        lda #$FF
        sta $53
        lda $13
        bne @b1
        bit $C083
        bit $C083
        bra @go
@b1:    bit $C08B
        bit $C08B
@go:    lda $12
        cmp #2
        bcc @vfs
        lda $16
        sta K_PRC_USER_PTR
        lda $17
        sta K_PRC_USER_PTR+1
        ldx #0
        lda $12
        cmp #2
        beq :+
        ldx #2
:       lda $11
        ldy $10
        jsr $E106
        bra @done
@vfs:   lda $16
        sta K_CPY_PROC
        lda $17
        sta K_CPY_PROC+1
        lda $18
        sta K_CPY_MAIN
        lda $19
        sta K_CPY_MAIN+1
        lda $10
        sta K_CPY_LEN
        ldx #0
        lda $12
        beq :+
        ldx #2
:       lda $11
        jsr $E103
@done:  php
        pla
        sta $1D
        lda $C011
        sta $1A
        lda $C013
        sta $1B
        lda $C014
        sta $1C
        lda $C016
        sta $1E
        lda #$A5
        sta $14
        jmp $0500
