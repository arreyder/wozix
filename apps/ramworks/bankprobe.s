; BANKPROBE -- count RAMWorks-style auxiliary banks and detect aliasing.
;
; Access path: 80STORE on + PAGE2 maps $0400-$07FF to the *aux* bank selected
; by the RAMWorks bank register ($C073, write-only). Unlike RAMRD, this does
; not redirect instruction fetch, so the probe can run from $2000.
; Probe cell: aux $0400/$0401 of every bank number 0..255 (bank 0's $0400 is
; part of the 80-column text page: harmless, and restored).
;
;   1. save the two probe bytes of every bank number (ascending)
;   2. write signature (b, b^$A5) to banks 255..0 (descending)
;   3. read back ascending: a bank is "present and distinct" iff it still
;      holds its own signature (an alias of a lower bank was overwritten
;      later by that lower bank's signature; an absent bank reads junk)
;   4. restore every saved byte, reselect bank 0, PAGE1, 80STORE off
;
; Mailbox payload ($0308): count of present banks (0..256 -> stored as
; count low byte, $0309 = count high byte), then a 32-byte bitmap
; ($030A-$0329, bit n of byte n/8 = bank n present), highest bank at $032A.

        .setcpu "65SC02"   ; base CMOS
        .include "../common/a2.inc"

RWBANK    = $C073

        .zeropage
b:      .res 1
cntlo:  .res 1
cnthi:  .res 1
hi:     .res 1
tmp:    .res 1

        .segment "CODE"
start:  ldx #31                 ; BSS is not zeroed by the ProDOS loader
@clr:   stz bitmap,x
        dex
        bpl @clr
        sei
        sta SET80STORE
        sta HISCR               ; with 80STORE: $0400-$07FF -> aux

        ldx #0                  ; 1. save
@sv:    stx RWBANK
        lda $0400
        sta save0,x
        lda $0401
        sta save1,x
        inx
        bne @sv

        ldx #$FF                ; 2. write signatures, descending
@wr:    stx RWBANK
        stx $0400
        txa
        eor #$A5
        sta $0401
        dex
        cpx #$FF
        bne @wr

        stz cntlo               ; 3. read back ascending
        stz cnthi
        stz hi
        ldx #0
@rd:    stx RWBANK
        cpx $0400
        bne @no
        txa
        eor #$A5
        cmp $0401
        bne @no
        stx hi
        inc cntlo
        bne :+
        inc cnthi
:       txa                     ; set bitmap bit x
        and #7
        tay
        lda bits,y
        sta tmp
        txa
        lsr a
        lsr a
        lsr a
        tay
        lda bitmap,y
        ora tmp
        sta bitmap,y
@no:    inx
        bne @rd

        ldx #0                  ; 4. restore
@rs:    stx RWBANK
        lda save0,x
        sta $0400
        lda save1,x
        sta $0401
        inx
        bne @rs
        stz RWBANK
        sta LOWSCR
        sta CLR80STORE
        cli

        ldx #0                  ; mailbox
@mb:    lda mbhdr,x
        sta MBOX,x
        inx
        cpx #8
        bne @mb
        lda cntlo
        sta MBOX+8
        lda cnthi
        sta MBOX+9
        ldx #31
@bm:    lda bitmap,x
        sta MBOX+10,x
        dex
        bpl @bm
        lda hi
        sta MBOX+42

        jsr HOME                ; report on screen
        ldx #0
@m1:    lda msg1,x
        beq @m1d
        ora #$80
        jsr COUT
        inx
        bra @m1
@m1d:   lda cnthi
        jsr PRBYTE
        lda cntlo
        jsr PRBYTE
        ldx #0
@m2:    lda msg2,x
        beq @m2d
        ora #$80
        jsr COUT
        inx
        bra @m2
@m2d:   lda hi
        jsr PRBYTE
        jsr CROUT
        jmp wait_quit

        .include "../common/progutil.inc"

        .segment "RODATA"
bits:   .byte $01,$02,$04,$08,$10,$20,$40,$80
mbhdr:  .byte "A2LB", 2, 0, 0, 1
msg1:   .byte "RAMWORKS BANKS PRESENT: $", 0
msg2:   .byte " HIGHEST: $", 0
mbdata = mbhdr                  ; (progutil's mbox_done is unused here)
mbdata_len = 8

        .segment "BSS"
save0:  .res 256
save1:  .res 256
bitmap: .res 32
