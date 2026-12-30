; A2-3020: resident maux syscall gate for running the shipped 65C02
; /bin/{mkdir,rmdir,rm,chmod} binaries under tools/a2emu65 for CLI/usage/
; option-error cases (no VFS calls are reached by these argv-only cases).
; Reused unchanged from the A2-3010/A2-2980 test gate layout:
; entry at $FF00 jumps to $F800 in ROM and LC RAM; syscall ABI A=parmlo,
; X=parmhi, Y=call ($02 exit, $C8 open, $CA read, $CB write, $CC close);
; state at $C100, stdout at $A000, stderr at $B000.
ST_OPENCOUNT = $C100
ST_FAILOPEN  = $C101
ST_STATUS    = $C102
ST_MARK      = $C103
ST_OUTLEN    = $C104
ST_ERRLEN    = $C106
ST_OVERFLOW  = $C108
ST_CALL      = $C109
ST_PARMLO    = $C10A
ST_PARMHI    = $C10B
ST_ENTRYX    = $C10C
ST_ENTRYY    = $C10D
ST_SAVEZP    = $C110
ST_N         = $C118
ST_AVAIL     = $C11A
ST_TBASE     = $C11C
ST_MAX       = $C11E
ST_LEN       = $C120
ST_WHICH     = $C122
ST_SRCBUF    = $C123
ST_CHUNK     = $C125
ST_DESCS     = $C200

OUT_BUF      = $A000
ERR_BUF      = $B000

Z_SRC        = $F0
Z_DST        = $F2
Z_CNT        = $F4

.segment "CODE"

code_start:
    sta ST_PARMLO
    stx ST_PARMHI
    sty ST_CALL
    stx ST_ENTRYX
    sty ST_ENTRYY
    ldx #7
@sv: lda $F0,x
    sta ST_SAVEZP,x
    dex
    bpl @sv
    ldy ST_CALL
    cpy #$02
    bne @d1
    jmp do_exit
@d1:
    cpy #$CA
    bne @d2
    jmp do_read
@d2:
    cpy #$CB
    bne @d3
    jmp do_write
@d3:
    cpy #$C8
    bne @d4
    jmp do_open
@d4:
    cpy #$CC
    bne @d5
    jmp do_close
@d5:
    lda #$E2
    sec
    jmp finish

do_exit:
    lda ST_PARMLO
    sta Z_SRC
    lda ST_PARMHI
    sta Z_SRC+1
    ldy #0
    lda (Z_SRC),y
    sta ST_STATUS
    lda #$EE
    sta ST_MARK
    brk

do_open:
    lda ST_FAILOPEN
    beq @normal
    lda ST_OPENCOUNT
    clc
    adc #1
    cmp ST_FAILOPEN
    bne @normal
    lda #0
    sta ST_FAILOPEN
    lda #$46
    sec
    jmp finish
@normal:
    lda ST_OPENCOUNT
    cmp #15
    bcs @bad
    tax
    inc ST_OPENCOUNT
    clc
    adc #3
    pha
    lda ST_PARMLO
    sta Z_SRC
    lda ST_PARMHI
    sta Z_SRC+1
    pla
    ldy #5
    sta (Z_SRC),y
    lda #0
    clc
    jmp finish
@bad:
    lda #$42
    sec
    jmp finish

do_close:
    lda #0
    clc
    jmp finish

do_read:
    lda ST_PARMLO
    sta Z_SRC
    lda ST_PARMHI
    sta Z_SRC+1
    ldy #1
    lda (Z_SRC),y
    bne @notstdin
    ldx #120
    bra @haveslot
@notstdin:
    sec
    sbc #3
    bcs @fdok
    jmp @badfd
@fdok:
    cmp #15
    bcc @fd2
    jmp @badfd
@fd2:
    asl a
    asl a
    asl a
    tax
@haveslot:
    ldy #2
    lda (Z_SRC),y
    sta Z_DST
    ldy #3
    lda (Z_SRC),y
    sta Z_DST+1
    ldy #4
    lda (Z_SRC),y
    sta Z_CNT
    ldy #5
    lda (Z_SRC),y
    sta Z_CNT+1
    lda ST_DESCS+2,x
    sec
    sbc ST_DESCS+4,x
    sta ST_AVAIL
    lda ST_DESCS+3,x
    sbc ST_DESCS+5,x
    sta ST_AVAIL+1
    lda Z_CNT+1
    cmp ST_AVAIL+1
    bcc @use_req
    bne @use_avail
    lda Z_CNT
    cmp ST_AVAIL
    bcc @use_req
@use_avail:
    lda ST_AVAIL
    sta Z_CNT
    lda ST_AVAIL+1
    sta Z_CNT+1
@use_req:
    lda ST_CHUNK
    beq @nochunk
    lda Z_CNT+1
    bne @clampchunk
    lda Z_CNT
    cmp ST_CHUNK
    bcc @nochunk
    beq @nochunk
@clampchunk:
    lda ST_CHUNK
    sta Z_CNT
    lda #0
    sta Z_CNT+1
@nochunk:
    lda ST_DESCS,x
    clc
    adc ST_DESCS+4,x
    sta Z_SRC
    lda ST_DESCS+1,x
    adc ST_DESCS+5,x
    sta Z_SRC+1
    lda Z_CNT
    sta ST_N
    lda Z_CNT+1
    sta ST_N+1
    jsr copy_bytes
    clc
    lda ST_DESCS+4,x
    adc ST_N
    sta ST_DESCS+4,x
    lda ST_DESCS+5,x
    adc ST_N+1
    sta ST_DESCS+5,x
    lda ST_PARMLO
    sta Z_SRC
    lda ST_PARMHI
    sta Z_SRC+1
    ldy #6
    lda ST_N
    sta (Z_SRC),y
    ldy #7
    lda ST_N+1
    sta (Z_SRC),y
    lda #0
    clc
    jmp finish
@badfd:
    lda #$43
    sec
    jmp finish

do_write:
    lda ST_PARMLO
    sta Z_SRC
    lda ST_PARMHI
    sta Z_SRC+1
    ldy #1
    lda (Z_SRC),y
    cmp #1
    beq @wout
    cmp #2
    beq @werr
    lda #$43
    sec
    jmp finish
@wout:
    lda #<OUT_BUF
    sta ST_TBASE
    lda #>OUT_BUF
    sta ST_TBASE+1
    lda #$00
    sta ST_MAX
    lda #$10
    sta ST_MAX+1
    lda ST_OUTLEN
    sta ST_LEN
    lda ST_OUTLEN+1
    sta ST_LEN+1
    lda #1
    sta ST_WHICH
    bra @wcommon
@werr:
    lda #<ERR_BUF
    sta ST_TBASE
    lda #>ERR_BUF
    sta ST_TBASE+1
    lda #$00
    sta ST_MAX
    lda #$07
    sta ST_MAX+1
    lda ST_ERRLEN
    sta ST_LEN
    lda ST_ERRLEN+1
    sta ST_LEN+1
    lda #2
    sta ST_WHICH
@wcommon:
    ldy #2
    lda (Z_SRC),y
    sta ST_SRCBUF
    ldy #3
    lda (Z_SRC),y
    sta ST_SRCBUF+1
    ldy #4
    lda (Z_SRC),y
    sta Z_CNT
    ldy #5
    lda (Z_SRC),y
    sta Z_CNT+1
    lda ST_MAX
    sec
    sbc ST_LEN
    sta ST_AVAIL
    lda ST_MAX+1
    sbc ST_LEN+1
    sta ST_AVAIL+1
    lda Z_CNT+1
    cmp ST_AVAIL+1
    bcc @fits
    bne @clamp
    lda Z_CNT
    cmp ST_AVAIL
    bcc @fits
    beq @fits
@clamp:
    lda ST_AVAIL
    sta Z_CNT
    lda ST_AVAIL+1
    sta Z_CNT+1
    lda #1
    sta ST_OVERFLOW
@fits:
    lda Z_CNT
    sta ST_N
    lda Z_CNT+1
    sta ST_N+1
    lda ST_TBASE
    clc
    adc ST_LEN
    sta Z_DST
    lda ST_TBASE+1
    adc ST_LEN+1
    sta Z_DST+1
    lda ST_SRCBUF
    sta Z_SRC
    lda ST_SRCBUF+1
    sta Z_SRC+1
    jsr copy_bytes
    lda ST_WHICH
    cmp #1
    bne @werrupdate
    lda ST_OUTLEN
    clc
    adc ST_N
    sta ST_OUTLEN
    lda ST_OUTLEN+1
    adc ST_N+1
    sta ST_OUTLEN+1
    bra @wtrans
@werrupdate:
    lda ST_ERRLEN
    clc
    adc ST_N
    sta ST_ERRLEN
    lda ST_ERRLEN+1
    adc ST_N+1
    sta ST_ERRLEN+1
@wtrans:
    lda ST_PARMLO
    sta Z_SRC
    lda ST_PARMHI
    sta Z_SRC+1
    ldy #6
    lda ST_N
    sta (Z_SRC),y
    ldy #7
    lda ST_N+1
    sta (Z_SRC),y
    lda #0
    clc
    jmp finish

copy_bytes:
    ldy #0
@loop:
    lda Z_CNT
    ora Z_CNT+1
    beq @done
    lda (Z_SRC),y
    sta (Z_DST),y
    inc Z_SRC
    bne @n1
    inc Z_SRC+1
@n1: inc Z_DST
    bne @n2
    inc Z_DST+1
@n2: lda Z_CNT
    bne @n3
    dec Z_CNT+1
@n3: dec Z_CNT
    bra @loop
@done:
    rts

finish:
    pha
    ldx #7
@rs: lda ST_SAVEZP,x
    sta $F0,x
    dex
    bpl @rs
    pla
    ldx ST_ENTRYX
    ldy ST_ENTRYY
    rts

.res $0700 - (* - code_start)
gate_entry:
    jmp code_start
