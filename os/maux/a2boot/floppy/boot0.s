; boot0.s -- track 0, sector 0 of an a2boot floppy (A2-932). The Disk II card's
; boot ROM reads this one sector to $0800 and jumps to $0801 with X = slot * 16.
; It carries the whole GCR 6-and-2 decoder (the decode table, the address and data
; fields, the checksum, the 2-bit pieces put back) and uses it to read two more
; sectors, boot1, to $0900 and run it. boot1 (boot1.s) calls `rdsec` here to read
; the rest.
;
; NMOS 6502 instructions only, at most 256 bytes. The disk is read the way the
; Disk II's own ROM reads it, and the nibble loops have the same cycle counts:
; the 6-and-2 data loops take 28 cycles from one nibble to the next, and a nibble
; comes every 32.
;
; Zero page: ptr, slot, and the cells below. $26/$27 and $2B are where the Disk II
; ROM keeps its buffer pointer and slot, and nothing here needs them kept.
        .setcpu "6502"
        .export rdsec, nib, rdata, rdata_end    ; the last two for the CPU harness

ptr       = $26                 ; where the sector goes
slot      = $2B                 ; slot * 16
fld       = $30                 ; the address field: +0 checksum, +1 sector, +2 track, +3 volume
tmp       = $34
cs        = $35
try       = $36
want_trk  = $37
want_sec  = $38

TABLE     = $02D6               ; nibble $96-$FF -> 6 bits (the ROM's $0356 + nibble - $80)
AUX       = $0300               ; the 86 two-bit pieces

BOOT1     = $0900
BOOT1_SEC = 2                   ; boot1 is in physical sectors 2 and 4 of track 0
TRIES     = 48                  ; address fields looked at before giving up: 3 turns

        .org $0800
        .byte   1               ; the ROM's sector count

boot:   sei                     ; the nibble loops are not to be interrupted
        cld
        stx     slot
        ; ---- the decode table: the 64 disk bytes with two adjacent 1 bits and no
        ; two adjacent 0 bits (and not $AA, $D5), in numeric order, to 0..63
        ldy     #0
        ldx     #3
@t1:    stx     tmp
        txa
        asl     a
        bit     tmp
        beq     @t2             ; no two adjacent 1 bits
        ora     tmp
        eor     #$FF
        and     #$7E
@t3:    bcs     @t2             ; two adjacent 0 bits
        lsr     a
        bne     @t3
        tya
        sta     TABLE+$80,x
        iny
@t2:    inx
        bpl     @t1
        ; ---- the drive: read mode, motor on (the ROM left it spinning on track 0)
        ldx     slot
        lda     $C08E,x
        lda     $C08C,x
        lda     $C089,x
        ; ---- boot1 to $0900: physical sectors 2 and 4 of track 0
        lda     #BOOT1_SEC
        sta     want_sec
        lda     #0
        sta     want_trk
        sta     ptr
        lda     #>BOOT1
        sta     ptr+1
@boot1: jsr     rdsec
        bcs     @boot1          ; a bad sector is read again (boot1 counts and reports)
        inc     ptr+1
        inc     want_sec
        inc     want_sec
        lda     want_sec
        cmp     #BOOT1_SEC+4
        bne     @boot1
        jmp     BOOT1

; the next nibble, by polling the card's data latch
nib:    lda     $C08C,x
        bpl     nib
        rts

; wait for D5 AA, then the nibble after them in A
pro:    jsr     nib
@d5:    cmp     #$D5
        bne     pro
        jsr     nib
        cmp     #$AA
        bne     @d5
        jmp     nib

; Read physical sector `want_sec` of track `want_trk` to (ptr), decoded. C clear:
; done, with X = slot * 16 again; C set: the data checksum failed, or TRIES address
; fields went by and none was the one. A, Y, tmp, cs, fld are used.
rdsec:  lda     #TRIES
        sta     try
@find:  jsr     pro
        cmp     #$96            ; an address field
        bne     @find
        lda     #0
        sta     cs
        ldy     #3
@fld:   jsr     nib             ; four 4-and-4 values: volume, track, sector, checksum
        rol     a               ; (carry is 1 here: a nibble's top bit, or CMP equal)
        sta     tmp
        jsr     nib
        and     tmp
        sta     fld,y
        eor     cs
        sta     cs
        dey
        bpl     @fld            ; cs is 0 if the checksum is right
        lda     fld+2
        eor     want_trk
        sta     tmp
        lda     fld+1
        eor     want_sec
        ora     tmp
        ora     cs
        beq     @data
@mis:   dec     try
        bne     @find
        sec
        rts
@data:  jsr     pro             ; a data field
        cmp     #$AD
        bne     @mis
        ; 86 nibbles of two-bit pieces, the first of them to AUX+$55
rdata:  lda     #0
        ldy     #$56
@a:     sty     tmp
@a1:    ldy     $C08C,x
        bpl     @a1
        eor     TABLE,y
        ldy     tmp
        dey
        sta     AUX,y
        bne     @a
        ; 256 nibbles of the top six bits
@b:     sty     tmp
@b1:    ldy     $C08C,x
        bpl     @b1
        eor     TABLE,y
        ldy     tmp
        sta     (ptr),y
        iny
        bne     @b
        ; the checksum nibble
@c:     ldy     $C08C,x
        bpl     @c
        eor     TABLE,y
        bne     rbad
rdata_end:
        ; the two-bit pieces back into the low bits
        ldy     #0
@p0:    ldx     #$56
@p1:    dex
        bmi     @p0
        lda     (ptr),y
        lsr     AUX,x
        rol     a
        lsr     AUX,x
        rol     a
        sta     (ptr),y
        iny
        bne     @p1
        ldx     slot
        clc
        rts
rbad:   ldx     slot
        sec
        rts
