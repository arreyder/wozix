; nsc.s -- /lib/drv/nsc.drv: the No-Slot Clock (Dallas DS1216E "SmartWatch") read
; at boot, and the system clock set from it (A2-929).
;
; The chip sits between the //e's CD ROM and its socket. It watches the ROM's
; address lines A0 and A2 and answers on D0:
;
;   read $C304       A2 high: the pattern pointer goes back to the start
;   64 reads of      A2 low, A0 = the next pattern bit, LSB first, of
;     $C300/$C301    $C5 $3A $A3 $5C $C5 $3A $A3 $5C; a wrong bit switches the
;                    chip off until the next reset read
;   64 reads of $C300  D0 = the next clock bit, LSB first: hundredths, seconds,
;                    minutes, hours, day of week, date, month, year (BCD)
;
; $C3xx is the CD ROM's (the 80-column firmware) only while slot 3's ROM is not
; selected, so SLOTC3ROM ($C017) is read, forced off ($C00A) and put back
; ($C00B). Interrupts are masked across those 128 reads only (about 3,000
; cycles), as found afterwards. The language card is not touched: this code
; runs from the card's RAM, which stays mapped. What is read is checked (BCD
; digits, ranges, the days of the month, 12- or 24-hour mode), so a machine
; without the chip, whose reads give back the ROM's own bit, is "no clock found".
;
; init (called by __init, see os/maux/direct/README.md): in nothing; out A:X ->
; the result record: Unix seconds (4 bytes, 0 = no clock) then a text. C clear.
; The time is read as UTC (the chip has no zone). Two-digit years 70-99 are
; 1970-1999 and 00-69 are 2000-2069.
        .setcpu "65C02"
        .include "drv.inc"

NSC_RESET = $C304
NSC_BIT   = $C300                       ; + A0
RDC3ROM   = $C017
INTC3ROM  = $C00A
SLOTC3ROM = $C00B

        .segment "CODE"
        drv_header "nsc", DRVT_RTC, 0, init, 0

init:
        stz res                         ; no clock until one has been read
        stz res+1
        stz res+2
        stz res+3
        php
        sei
        lda RDC3ROM
        pha                             ; bit 7: slot 3's ROM was selected
        sta INTC3ROM
        lda NSC_RESET
        ldy #0
@pbyte: lda pattern,y
        sta cur
        lda #8
        sta cnt
@pbit:  lsr cur
        lda #0
        rol a
        tax
        lda NSC_BIT,x                   ; A0 = this bit
        dec cnt
        bne @pbit
        iny
        cpy #8
        bne @pbyte
        ldx #0
@dbyte: ldy #8
@dbit:  lda NSC_BIT                     ; D0 = this bit
        lsr a
        ror reg,x
        dey
        bne @dbit
        inx
        cpx #8
        bne @dbyte
        pla
        bpl @c3
        sta SLOTC3ROM                   ; slot 3's ROM again
@c3:    plp
        jsr decode_time
        bcs @none
        jsr decode_date
        bcs @none
        jsr seconds
        jsr describe
        lda #<res
        ldx #>res
        clc
        rts
@none:  ldx #0
:       lda m_none,x
        sta text,x
        inx
        cpx #m_none_end - m_none
        bne :-
        lda #<res
        ldx #>res
        clc
        rts

; BCD A to binary in A; C set if either digit is above 9. Keeps X and Y.
bin:    pha
        and #$0F
        cmp #10
        bcs @bad1
        sta tmp                         ; the ones
        pla
        lsr a
        lsr a
        lsr a
        lsr a
        cmp #10
        bcs @bad
        sta t2
        asl a                           ; 2 * tens
        asl a                           ; 4
        asl a                           ; 8
        clc
        adc t2
        adc t2                          ; 10 * tens
        adc tmp
        clc
        rts
@bad1:  pla
@bad:   sec
        rts

; the time registers into the fields below, or C set if they are not a clock
decode_time:
        lda reg
        jsr bin
        bcs @bad
        lda reg+1
        jsr bin
        bcs @bad
        cmp #60
        bcs @bad
        sta secs
        lda reg+2
        jsr bin
        bcs @bad
        cmp #60
        bcs @bad
        sta mins
        lda reg+3
        bmi @h12
        and #$3F                        ; 24-hour: BCD 00-23
        jsr bin
        bcs @bad
        cmp #24
        bcs @bad
        bra @hour
@h12:   and #$1F                        ; 12-hour: BCD 1-12, bit 5 is PM
        jsr bin
        bcs @bad
        cmp #1
        bcc @bad
        cmp #13
        bcs @bad
        cmp #12
        bne @not12
        lda #0                          ; 12 AM is hour 0, 12 PM is 12
@not12: pha
        lda reg+3
        and #$20                        ; PM
        beq @am
        pla
        clc
        adc #12
        bra @hour
@am:    pla
@hour:  sta hrs
        clc
        rts
@bad:   sec
        rts

; ... and the date registers
decode_date:
        lda reg+4
        and #7                          ; day of week 1-7 (the rest are the
        beq @bad                        ; oscillator and reset bits)
        lda reg+6
        jsr bin
        bcs @bad
        cmp #1
        bcc @bad
        cmp #13
        bcs @bad
        sta mon
        lda reg+7
        jsr bin
        bcs @bad
        sta yy
        lda reg+5
        jsr bin
        bcs @bad
        cmp #1
        bcc @bad
        sta day
        ldx mon
        lda mdays-1,x
        cpx #2
        bne @dim
        pha
        lda yy
        and #3                          ; a leap year: 1972, ... 2000, ... 2068
        bne @nol
        pla
        lda #29
        bra @dim
@nol:   pla
@dim:   cmp day                         ; days in the month < the date
        bcc @bad
        clc
        rts
@bad:   sec
        rts

; Unix seconds of the decoded fields, into res
seconds:
        lda yy
        cmp #70
        bcs @c19
        clc
        adc #30
        bra @yr
@c19:   sbc #70                          ; carry set: yy - 70
@yr:    sta yr                          ; years since 1970, 0-99
        stz days
        stz days+1
        tax
        beq @y0
@y365:  clc
        lda days
        adc #<365
        sta days
        lda days+1
        adc #>365
        sta days+1
        dex
        bne @y365
@y0:    clc                             ; leap days in 1970 .. year-1:
        lda yr                          ; (1969 + yr) / 4 - 492
        adc #<1969
        sta t16
        lda #>1969
        adc #0
        sta t16+1
        lsr t16+1
        ror t16
        lsr t16+1
        ror t16
        sec
        lda t16
        sbc #<492
        sta t16
        lda t16+1
        sbc #>492
        sta t16+1
        clc
        lda days
        adc t16
        sta days
        lda days+1
        adc t16+1
        sta days+1
        lda mon                         ; days before the month
        dec a
        asl a
        tax
        clc
        lda days
        adc cum,x
        sta days
        lda days+1
        adc cum+1,x
        sta days+1
        lda mon                         ; the 29th of February, once past it
        cmp #3
        bcc @nol
        lda yy
        and #3
        bne @nol
        inc days
        bne @nol
        inc days+1
@nol:   lda day                         ; + date - 1
        dec a
        clc
        adc days
        sta days
        bcc @d
        inc days+1
@d:     lda days                        ; seconds = ((days * 24 + hours) * 60
        sta acc                         ;    + minutes) * 60 + seconds
        lda days+1
        sta acc+1
        stz acc+2
        stz acc+3
        ldx #24
        jsr mulk
        lda hrs
        jsr add8
        ldx #60
        jsr mulk
        lda mins
        jsr add8
        ldx #60
        jsr mulk
        lda secs
        jsr add8
        ldx #3
:       lda acc,x
        sta res,x
        dex
        bpl :-
        rts

; acc = acc * X (X >= 2), by adding
mulk:   ldy #3
:       lda acc,y
        sta op,y
        dey
        bpl :-
        dex
@add:   clc
        lda acc
        adc op
        sta acc
        lda acc+1
        adc op+1
        sta acc+1
        lda acc+2
        adc op+2
        sta acc+2
        lda acc+3
        adc op+3
        sta acc+3
        dex
        bne @add
        rts

; acc = acc + A
add8:   clc
        adc acc
        sta acc
        bcc @d
        inc acc+1
        bne @d
        inc acc+2
        bne @d
        inc acc+3
@d:     rts

; the text "No-Slot Clock YYYY-MM-DD HH:MM:SS" from the fields and registers
describe:
        ldx #m_clock_end - m_clock - 1
:       lda m_clock,x
        sta text,x
        dex
        bpl :-
        ldy #14
        lda #$20                        ; the century: 20xx, or 19xx from 70
        ldx yy
        cpx #70
        bcc :+
        lda #$19
:       jsr ph2
        lda reg+7
        jsr ph2
        iny
        lda reg+6
        jsr ph2
        iny
        lda reg+5
        jsr ph2
        iny
        lda hrs                         ; binary to BCD (it was 12-hour, maybe)
        ldx #0
:       cmp #10
        bcc :+
        sbc #10
        inx
        bra :-
:       sta tmp
        txa
        asl a
        asl a
        asl a
        asl a
        ora tmp
        jsr ph2
        iny
        lda reg+2
        jsr ph2
        iny
        lda reg+1
        ; fall through
; two digits of the BCD byte in A at text,y; y moves past them
ph2:    pha
        lsr a
        lsr a
        lsr a
        lsr a
        ora #'0'
        sta text,y
        iny
        pla
        and #$0F
        ora #'0'
        sta text,y
        iny
        rts

pattern: .byte $C5, $3A, $A3, $5C, $C5, $3A, $A3, $5C
mdays:   .byte 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
cum:     .word 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334
m_clock: .byte "No-Slot Clock 0000-00-00 00:00:00", 0
m_clock_end:
m_none:  .byte "no clock found", 0
m_none_end:

; variables (the card is write-enabled while init runs)
cur:     .res 1
cnt:     .res 1
tmp:     .res 1
t2:      .res 1
reg:     .res 8
secs:    .res 1
mins:    .res 1
hrs:     .res 1
mon:     .res 1
yy:      .res 1
yr:      .res 1
day:     .res 1
days:    .res 2
t16:     .res 2
acc:     .res 4
op:      .res 4
res:     .res 4                         ; the result record: seconds, then the text
text:    .res 36
drv_end:
