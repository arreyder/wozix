; rwmain_asm.s -- Main-context RamWorks bank copies on maux's page-1
; COPYIN_ENTRY/COPYOUT_ENTRY (A2-568). Interface: rwmain.inc.
;
; COPYOUT_ENTRY copies K_CPY_LEN bytes Main (K_CPY_MAIN) -> aux
; (K_CPY_PROC) with RAMWRT flipped inside page 1; COPYIN_ENTRY copies aux
; -> Main with RAMRD flipped inside page 1 (maux-patched 7a1104d,
; entry2.s CPOLC_SRC/CPILC_SRC). This file never flips RAMRD/RAMWRT
; itself, so it can live anywhere in Main RAM (flat kernel or a segment).
;
; Window per chunk (RW_CHUNK=32): SEI, [80STORE/PAGE2 off], $C073=bank,
; JSR COPYxx (~545 cycles for 32 B), $C073=rw_cur_bank, [80STORE back],
; CLI: about 575 cycles.

        .setcpu "65SC02"
        .include "vfsp1.inc"
        .include "rwmain.inc"

.ifndef RW_PROBE
RW_PROBE = $BFF0        ; aux probe cell for rw_alias_check (restored)
.endif

RWBANK     = $C073
CLR80STORE = $C000
SET80STORE = $C001
RDRAMRD    = $C013
RDRAMWRT   = $C014
RDALTZP    = $C016
RD80STORE  = $C018
RDPAGE2    = $C01C
PAGE2OFF   = $C054
PAGE2ON    = $C055

.macro STATECHK target
        bit RDALTZP
        bmi target
        bit RDRAMRD
        bmi target
        bit RDRAMWRT
        bmi target
.endmacro

        .segment "CODE"

rw_mbox_in:
        STATECHK err_state
        ldy #0                  ; Main -> aux
        bra mbox
rw_mbox_out:
        STATECHK err_state
        ldy #$80                ; aux -> Main
mbox:   lda #<BANK59_MBOX
        sta rw_aux
        lda #>BANK59_MBOX
        sta rw_aux+1
        lda #<RW_MBOX
        sta rw_main
        lda #>RW_MBOX
        sta rw_main+1
        lda #16
        sta rw_len
        stz rw_len+1
        lda #RW_VFS_BANK
        bra rw_copy_y

err_state:
        lda #RWE_STATE
        sec
        rts
err_bank:
        lda #RWE_BANK
        sec
        rts
err_len:
        lda #RWE_LEN
        sec
        rts
err_range:
        lda #RWE_RANGE
        sec
        rts
rw_copy_to_bank:
        ldy #0
        bra rw_copy
rw_copy_from_bank:
        ldy #$80
rw_copy:
        STATECHK err_state      ; before any store (RAMWRT would divert it)
rw_copy_y:
        cmp #RW_MAX_BANKS
        bcs err_bank
        sta tbank
        sty tdir
        php                     ; chk_win adds: binary mode from here on
        cld
        lda rw_len              ; 1 <= len <= 1024
        ora rw_len+1
        beq @elen
        lda rw_len+1
        cmp #4
        bcc :+
        bne @elen
        lda rw_len
        bne @elen
:       lda rw_aux
        ldx rw_aux+1
        jsr chk_win
        bcs @erng
        lda rw_main
        ldx rw_main+1
        jsr chk_win
        bcc @go
@erng:  plp
        bra err_range
@elen:  plp
        bra err_len
@go:
        ldx #5                  ; save K_CPY_PROC..K_CPY_ERR
:       lda K_CPY_PROC,x
        pha
        dex
        bpl :-
        lda #0                  ; bit 7: 80STORE was on, bit 6: PAGE2 too
        bit RD80STORE
        bpl :+
        lda #$80
        bit RDPAGE2
        bpl :+
        ora #$40
:       sta f80
        lda rw_aux
        sta cur_aux
        lda rw_aux+1
        sta cur_aux+1
        lda rw_main
        sta cur_main
        lda rw_main+1
        sta cur_main+1
        lda rw_len
        sta left
        lda rw_len+1
        sta left+1
@chunk: lda left+1
        bne @full
        lda left
        cmp #RW_CHUNK
        bcc @set
@full:  lda #RW_CHUNK
@set:   sta K_CPY_LEN
        lda cur_aux
        sta K_CPY_PROC
        lda cur_aux+1
        sta K_CPY_PROC+1
        lda cur_main
        sta K_CPY_MAIN
        lda cur_main+1
        sta K_CPY_MAIN+1
        sei                     ; ---- window
        bit f80
        bpl :+
        sta PAGE2OFF
        sta CLR80STORE
:       lda tbank
        sta RWBANK
        bit tdir
        bmi @in
        jsr COPYOUT_ENTRY       ; Main -> aux
        bra @done
@in:    jsr COPYIN_ENTRY        ; aux -> Main
@done:  lda rw_cur_bank
        sta RWBANK
        bit f80
        bpl :+
        sta SET80STORE
        bvc :+
        sta PAGE2ON
:       cli                     ; ---- gap
        lda K_CPY_ERR
        bne @fault
        lda K_CPY_LEN           ; advance by this chunk
        clc
        adc cur_aux
        sta cur_aux
        bcc :+
        inc cur_aux+1
:       lda K_CPY_LEN
        clc
        adc cur_main
        sta cur_main
        bcc :+
        inc cur_main+1
:       sec
        lda left
        sbc K_CPY_LEN
        sta left
        bcs :+
        dec left+1
:       lda left
        ora left+1
        beq :+
        jmp @chunk
:       sei
        jsr cpy_restore
        plp
        clc
        rts
@fault: sei
        jsr cpy_restore
        plp
        lda #RWE_RANGE
        sec
        rts

; pull the six K_CPY bytes pushed above (under our return address)
cpy_restore:
        pla
        sta cret
        pla
        sta cret+1
        ldx #0
:       pla
        sta K_CPY_PROC,x
        inx
        cpx #6
        bne :-
        lda cret+1
        pha
        lda cret
        pha
        rts

; A/X = window start, rw_len = length. C=0 if start >= $0200 and
; start + len <= $C000 without wrapping.
chk_win:
        cpx #$02
        bcc @bad
        clc
        adc rw_len
        tay
        txa
        adc rw_len+1
        bcs @bad
        cmp #$C0
        bcc @ok
        bne @bad
        cpy #0
        bne @bad
@ok:    clc
        rts
@bad:   sec
        rts

; ------------------------------------------------------------------
; Boot only: alias self-test. Peeks/pokes are 1-byte COPYIN/COPYOUT
; calls, so this too runs from ordinary Main RAM. Masked throughout
; (boot time, before the scheduler).
        .segment "RWBOOT"
aerr_state:
        lda #RWE_STATE
        sec
        rts
aerr_bank:
        lda #RWE_BANK
        sec
        rts
aerr_range:
        lda #RWE_RANGE
        sec
        rts
rw_alias_check:
        STATECHK aerr_state
        lda rw_hi
        cmp #RW_MAX_BANKS
        bcs aerr_bank
        lda rw_lo
        cmp rw_hi
        beq :+
        bcs aerr_range
:       php
        sei
        cld
        ldx #5
:       lda K_CPY_PROC,x
        pha
        dex
        bpl :-
        lda #1
        sta K_CPY_LEN
        lda #<RW_PROBE
        sta K_CPY_PROC
        lda #>RW_PROBE
        sta K_CPY_PROC+1
        lda #<abyte
        sta K_CPY_MAIN
        lda #>abyte
        sta K_CPY_MAIN+1
        lda rw_lo
        sta cr
@r:     ldx #0
@m:     lda cr
        and masks,x
        jsr pair
        bcs @fail
        inx
        cpx #6
        bne @m
        lda rw_lo
        sta ca
@p:     lda ca
        cmp cr
        bcs @nextr
        jsr pair
        bcs @fail
        inc ca
        bra @p
@nextr: lda cr
        cmp rw_hi
        beq @ok
        inc cr
        bra @r
@ok:    jsr aend
        clc
        rts
@fail:  jsr aend
        ldx cpart
        lda cr
        sec
        rts
aend:   lda rw_cur_bank
        sta RWBANK
        pla                     ; our return address
        sta cret
        pla
        sta cret+1
        ldx #0
:       pla
        sta K_CPY_PROC,x
        inx
        cpx #6
        bne :-
        pla                     ; the caller's P
        sta aflags
        lda cret+1
        pha
        lda cret
        pha
        lda aflags
        pha
        plp
        rts

; A = partner; C=1 if bank cr aliases it. Preserves X.
pair:   sta cpart
        cmp cr
        beq @skip
        phx
        ldx cr
        jsr peek
        sta orig_r
        ldx cpart
        jsr peek
        sta orig_a
        lda cr
        eor #$A5
        ldx cr
        jsr poke
        lda cpart
        eor #$5A
        ldx cpart
        jsr poke
        ldx cr
        jsr peek
        sta got
        lda orig_a
        ldx cpart
        jsr poke
        lda orig_r
        ldx cr
        jsr poke
        plx
        lda cr
        eor #$A5
        cmp got
        bne @bad
@skip:  clc
        rts
@bad:   sec
        rts
peek:   stx RWBANK              ; X = bank -> A = aux[RW_PROBE]
        jsr COPYIN_ENTRY
        lda abyte
        rts
poke:   stx RWBANK              ; X = bank, A = value
        sta abyte
        jmp COPYOUT_ENTRY

masks:  .byte 31, 15, 7, 3, 1, 0

; ------------------------------------------------------------------
        .segment "DATA"
rw_aux:      .word 0
rw_main:     .word 0
rw_len:      .word 1024
rw_cur_bank: .byte 0
rw_lo:       .byte 59
rw_hi:       .byte 63
tbank:  .byte 0
tdir:   .byte 0
f80:    .byte 0
cur_aux:  .word 0
cur_main: .word 0
left:   .word 0
cret:   .word 0
aflags: .byte 0
cr:     .byte 0
ca:     .byte 0
cpart:  .byte 0
orig_r: .byte 0
orig_a: .byte 0
got:    .byte 0
abyte:  .byte 0
