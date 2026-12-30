; ROMDUMP -- dump the CPU-visible ROMs of an Apple IIe over a Super Serial
; Card, driving its 6551 ACIA directly (the SSC firmware is invisible while
; INTCXROM is set, so it cannot be used for output during the dump).
;
; Output: ASCII lines, CR LF terminated (host: cmd/a2romdump)
;   A2ROMDUMP 1 S<slot>              banner
;   R <tag> <addr> <len>             region header (hex)
;   D <addr> <32 bytes hex> <sum>    data; sum = (addrhi+addrlo+bytes) & $FF
;   E                                end
; Region tags:
;   IC  $C100-$CFFF with INTCXROM on   (system ROM CD chip, minus $C000 page)
;   LC  $D000-$FFFF, language card reading ROM ($C082)
;   Sn  $Cn00-$CnFF slot n ROM page    (INTCXROM off)
;   Xn  $C800-$CFFE after selecting slot n (expansion ROM window)
;
; Safety notes (Apple IIe Technical Reference Manual, ch. 5/6):
;   * $C000-$C0FF is I/O: never read here (reads have side effects).
;   * $CFFF releases every card's $C800 window: it is read deliberately
;     before selecting a slot, and never inside an Xn region.
;   * Reading $C3xx while SLOTC3ROM is off sets INTC8ROM; slot 3 is
;     therefore dumped last and has no Xn region.
;   * Interrupts are disabled for the whole run; on exit the machine is
;     left with INTCXROM off, the $C800 window released and the language
;     card reading ROM, then enters the monitor. Reboot before using DOS.

        .setcpu "65SC02"   ; base CMOS: no Rockwell bit ops, no WAI/STP (NCR/GTE enhancement-kit 65C02s lack them)

.ifndef SLOT
SLOT = 2                        ; SSC slot (planned configuration)
.endif
.ifndef RATE
RATE = $1E                      ; 6551 control: 1 stop, 8 data, 9600 baud
.endif

ACIA_DATA = $C088 + SLOT * 16
ACIA_STAT = $C089 + SLOT * 16
ACIA_CMD  = $C08A + SLOT * 16
ACIA_CTRL = $C08B + SLOT * 16

SETINTCXROM = $C007
CLRINTCXROM = $C006
LCROMREAD   = $C082
CLRROM      = $CFFF
MONZ        = $FF69

ptr   = $06                     ; $06-$09: free in monitor and Applesoft
cnt   = $08
sum   = $EB                     ; $EB-$EF: free in Applesoft
nline = $EC
tag0  = $ED
tag1  = $EE
slotn = $EF

        .segment "CODE"
start:  sei
        cld
        lda #$0B                ; no parity, no echo, no IRQs, DTR on
        sta ACIA_CMD
        lda #RATE
        sta ACIA_CTRL

        ldx #0
@ban:   lda banner,x
        beq @bd
        jsr tx
        inx
        bra @ban
@bd:    lda #'0' + SLOT
        jsr tx
        jsr crlf

        ; --- internal $C100-$CFFF
        sta SETINTCXROM
        lda #'I'
        ldx #'C'
        ldy #$C1
        jsr region_page         ; ptr = $C100
        lda #<$0F00
        sta cnt
        lda #>$0F00
        sta cnt+1
        jsr hdr_dump
        sta CLRINTCXROM

        ; --- language card ROM $D000-$FFFF
        lda LCROMREAD
        lda LCROMREAD
        lda #'L'
        ldx #'C'
        ldy #$D0
        jsr region_page
        lda #<$3000
        sta cnt
        lda #>$3000
        sta cnt+1
        jsr hdr_dump

        ; --- slot ROM pages and expansion windows (slot 3 page last)
        ldx #0
@slots: lda order,x
        beq @s3
        sta slotn
        phx
        lda CLRROM              ; release $C800 window
        lda slotn
        ora #$C0
        tay                     ; Y = $Cn
        lda #'S'
        ldx slotn
        jsr slot_tag
        jsr region_page
        lda #0
        sta cnt
        lda #1
        sta cnt+1               ; $0100 bytes; reading $Cnxx selects slot n
        jsr hdr_dump
        lda #'X'
        ldx slotn
        jsr slot_tag
        ldy #$C8
        jsr region_page
        lda #<$07FF             ; $C800-$CFFE: never touch $CFFF here
        sta cnt
        lda #>$07FF
        sta cnt+1
        jsr hdr_dump
        plx
        inx
        bra @slots
@s3:    lda CLRROM
        lda #'S'
        ldx #3
        jsr slot_tag
        ldy #$C3
        jsr region_page
        lda #0
        sta cnt
        lda #1
        sta cnt+1
        jsr hdr_dump
        lda CLRROM

        lda #'E'
        jsr tx
        jsr crlf
        jmp MONZ

; A = tag letter, X = slot number -> tag0/tag1 (falls through to rts)
slot_tag:
        sta tag0
        txa
        ora #'0'
        sta tag1
        lda tag0
        ldx tag1
        rts

; A,X = tag chars, Y = page -> tag0/tag1, ptr = Y:00
region_page:
        sta tag0
        stx tag1
        sty ptr+1
        stz ptr
        rts

; Emit "R tg aaaa llll" then dump cnt bytes from ptr.
hdr_dump:
        lda #'R'
        jsr tx
        jsr space
        lda tag0
        jsr tx
        lda tag1
        jsr tx
        jsr space
        lda ptr+1
        jsr hex
        lda ptr
        jsr hex
        jsr space
        lda cnt+1
        jsr hex
        lda cnt
        jsr hex
        jsr crlf
@line:  lda cnt                 ; done when cnt == 0
        ora cnt+1
        beq @done
        lda #'D'
        jsr tx
        jsr space
        lda ptr+1
        sta sum
        jsr hex
        lda ptr
        clc
        adc sum
        sta sum
        lda ptr
        jsr hex
        jsr space
        lda #32
        sta nline
@byte:  lda (ptr)
        pha
        clc
        adc sum
        sta sum
        pla
        jsr hex
        inc ptr
        bne :+
        inc ptr+1
:       lda cnt                 ; cnt--
        bne :+
        dec cnt+1
:       dec cnt
        lda cnt
        ora cnt+1
        beq @eol
        dec nline
        bne @byte
@eol:   jsr space
        lda sum
        jsr hex
        jsr crlf
        bra @line
@done:  rts

hex:    pha
        lsr a
        lsr a
        lsr a
        lsr a
        jsr nyb
        pla
        and #$0F
nyb:    ora #'0'
        cmp #'9' + 1
        bcc tx
        adc #6                  ; carry set: +7 -> 'A'..'F'
tx:     pha
@w:     lda ACIA_STAT
        and #$10                ; TDRE
        beq @w
        pla
        sta ACIA_DATA
        rts
space:  lda #' '
        bra tx
crlf:   lda #$0D
        jsr tx
        lda #$0A
        bra tx

        .segment "RODATA"
banner: .byte "A2ROMDUMP 1 S", 0
order:  .byte 1, 2, 4, 5, 6, 7, 0
