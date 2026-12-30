; RAMTEST -- full test of RAMWorks-style auxiliary RAM, $0200-$BFFF of every
; distinct bank except 0 (ProDOS's /RAM and the 80-column page).
;
; 1. find the distinct banks (BANKPROBE's method: descending signatures in
;    aux $0400/$0401 through 80STORE+PAGE2, read back ascending);
; 2. pass 0: write every byte of every bank with
;        pattern(bank, addr) = lo(addr) ^ hi(addr) ^ bank
;    then read every bank back and compare -- all writes before any read,
;    so one bank disturbing another (a decode fault) shows up too;
; 3. pass 1: the same with the pattern complemented (every bit both ways).
;
; Copies go through the IIe firmware's AUXMOVE ($C311), which runs from ROM,
; so instruction fetch never follows RAMRD into aux memory. 12 chunks per
; bank: $0200-$0FFF, then $1000-$BFFF in 4 KiB pieces; main $4000-$4FFF holds
; the pattern going out, $5000-$5FFF the data coming back.
;
; Mailbox payload ($0308): banks tested (lo, hi), errors (3 bytes, lo
; first), first error: bank, addr lo, addr hi, expected, got, pass.
; Screen: "RAMTEST nnnn BANKS, eeeeee ERRORS" (hex).

        .setcpu "65SC02"   ; base CMOS
        .include "../common/a2.inc"

RWBANK  = $C073
AUXMOVE = $C311
SETINTC3ROM = $C00A
A1L = $3C
A2L = $3E
A4L = $42
BUFOUT = $40                    ; page of the outgoing pattern buffer
BUFIN  = $50                    ; page of the incoming buffer

        .zeropage
bank:   .res 1
mask:   .res 1
pass:   .res 1
ci:     .res 1                  ; chunk index
pg:     .res 1                  ; page within chunk
ptr:    .res 2
ntest:  .res 2
errs:   .res 3
tmp:    .res 1

        .segment "CODE"
start:  ldx #31
@clr:   stz present,x
        dex
        bpl @clr
        stz errs
        stz errs+1
        stz errs+2
        stz ferr                ; no first error yet
        sei
        sta SETINTC3ROM         ; AUXMOVE lives in the internal $C3 ROM
.ifdef FAULTCHECK
        ; self-check build: claim banks 1-15 without probing, so on a card
        ; with fewer banks the aliases must show up as errors
        ldx #1
@fk:    jsr setbit
        inx
        cpx #16
        bne @fk
        lda #15
        sta ntest
        stz ntest+1
.else
        jsr probe
.endif

        stz pass
@pass:  lda pass
        beq :+
        lda #$FF
:       sta mask
        jsr allbanks_write
        jsr allbanks_verify
        inc pass
        lda pass
        cmp #2
        bne @pass

        stz RWBANK
        cli
        jsr report
        jmp wait_quit

; ---- probe: present[] bitmap of distinct banks, ntest = count (bank >= 1)
probe:  sta SET80STORE
        sta HISCR
        ldx #0
@sv:    stx RWBANK
        lda $0400
        sta save0,x
        lda $0401
        sta save1,x
        inx
        bne @sv
        ldx #$FF
@wr:    stx RWBANK
        stx $0400
        txa
        eor #$A5
        sta $0401
        dex
        cpx #$FF
        bne @wr
        stz ntest
        stz ntest+1
        ldx #1                  ; bank 0 is not tested
@rd:    stx RWBANK
        cpx $0400
        bne @no
        txa
        eor #$A5
        cmp $0401
        bne @no
        jsr setbit
        inc ntest
        bne @no
        inc ntest+1
@no:    inx
        bne @rd
        ldx #0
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
        rts

setbit: txa                     ; present[x/8] |= bit x%8
        and #7
        tay
        lda bits,y
        sta tmp
        txa
        lsr a
        lsr a
        lsr a
        tay
        lda present,y
        ora tmp
        sta present,y
        rts

; C set if bank X is present
isbank: txa
        and #7
        tay
        lda bits,y
        sta tmp
        txa
        lsr a
        lsr a
        lsr a
        tay
        lda present,y
        and tmp
        clc
        beq :+
        sec
:       rts

; ---- write every present bank
allbanks_write:
        ldx #1
@b:     jsr isbank
        bcc @next
        stx bank
        stx RWBANK
        stz ci
@c:     jsr fill                ; pattern for this chunk at $4000
        ldx ci                  ; AUXMOVE main $4000.. -> aux chunk
        stz A1L
        lda #BUFOUT
        sta A1L+1
        lda #$FF
        sta A2L
        lda clen,x
        clc
        adc #BUFOUT-1
        sta A2L+1
        stz A4L
        lda cstart,x
        sta A4L+1
        sec                     ; main -> aux
        jsr AUXMOVE
        inc ci
        lda ci
        cmp #NCHUNK
        bne @c
        ldx bank
@next:  inx
        bne @b
        rts

; ---- read back every present bank and compare
allbanks_verify:
        ldx #1
@b:     jsr isbank
        bcc @next
        stx bank
        stx RWBANK
        stz ci
@c:     ldx ci                  ; AUXMOVE aux chunk -> main $5000..
        stz A1L
        lda cstart,x
        sta A1L+1
        lda #$FF
        sta A2L
        lda cstart,x
        clc
        adc clen,x
        sec
        sbc #1
        sta A2L+1
        stz A4L
        lda #BUFIN
        sta A4L+1
        clc                     ; aux -> main
        jsr AUXMOVE
        jsr compare
        inc ci
        lda ci
        cmp #NCHUNK
        bne @c
        ldx bank
@next:  inx
        bne @b
        rts

; fill $4000+: byte y of page pg = y ^ (cstart+pg) ^ bank ^ mask
fill:   ldx ci
        lda cstart,x
        sta tmp                 ; aux page of the chunk's first page
        stz ptr
        lda #BUFOUT
        sta ptr+1
        lda clen,x
        sta pg
@p:     lda tmp
        eor bank
        eor mask
        tax                     ; X = page-constant part
        ldy #0
@y:     txa
        sta (ptr),y             ; byte = y ^ X: store X, then xor y in place
        tya
        eor (ptr),y
        sta (ptr),y
        iny
        bne @y
        inc ptr+1
        inc tmp
        dec pg
        bne @p
        rts

compare:
        ldx ci
        lda cstart,x
        sta tmp
        stz ptr
        lda #BUFIN
        sta ptr+1
        lda clen,x
        sta pg
@p:     lda tmp
        eor bank
        eor mask
        tax
        ldy #0
@y:     stx exp
        tya
        eor exp
        sta exp                 ; expected byte
        cmp (ptr),y
        beq @ok
        jsr bad
@ok:    iny
        bne @y
        inc ptr+1
        inc tmp
        dec pg
        bne @p
        rts

bad:    inc errs
        bne :+
        inc errs+1
        bne :+
        inc errs+2
:       lda ferr
        bne @r
        lda #1
        sta ferr
        lda bank
        sta fbank
        sty faddr               ; aux address = tmp:y
        lda tmp
        sta faddr+1
        lda exp
        sta fexp
        lda (ptr),y
        sta fgot
        lda pass
        sta fpass
@r:     rts

; ---- report: mailbox and screen
report: ldx #0
@mb:    lda mbhdr,x
        sta MBOX,x
        inx
        cpx #8
        bne @mb
        lda ntest
        sta MBOX_PROG
        lda ntest+1
        sta MBOX_PROG+1
        lda errs
        sta MBOX_PROG+2
        lda errs+1
        sta MBOX_PROG+3
        lda errs+2
        sta MBOX_PROG+4
        ldx #5
@fe:    lda fbank,x
        sta MBOX_PROG+5,x
        dex
        bpl @fe
        lda errs                ; fails byte: nonzero if any error
        ora errs+1
        ora errs+2
        beq :+
        lda #1
:       sta MBOX_FAILS
        jsr HOME
        ldx #0
        jsr prs
        lda ntest+1
        jsr PRBYTE
        lda ntest
        jsr PRBYTE
        ldx #msg2-msgs
        jsr prs
        lda errs+2
        jsr PRBYTE
        lda errs+1
        jsr PRBYTE
        lda errs
        jsr PRBYTE
        ldx #msg3-msgs
        jsr prs
        jmp CROUT

prs:    lda msgs,x
        beq @e
        ora #$80
        jsr COUT
        inx
        bra prs
@e:     rts

        .include "../common/progutil.inc"

        .segment "RODATA"
NCHUNK = 12
cstart: .byte $02, $10, $20, $30, $40, $50, $60, $70, $80, $90, $A0, $B0
clen:   .byte $0E, $10, $10, $10, $10, $10, $10, $10, $10, $10, $10, $10
bits:   .byte $01,$02,$04,$08,$10,$20,$40,$80
mbhdr:  .byte "A2LB", 2, 0, 0, 1
msgs:
msg1:   .byte "RAMTEST $", 0
msg2:   .byte " BANKS, $", 0
msg3:   .byte " ERRORS", 0
mbdata = mbhdr
mbdata_len = 8

        .segment "BSS"
save0:  .res 256
save1:  .res 256
present: .res 32
exp:    .res 1
ferr:   .res 1
fbank:  .res 1                  ; first error: bank, addr lo/hi, exp, got, pass
faddr:  .res 2
fexp:   .res 1
fgot:   .res 1
fpass:  .res 1
