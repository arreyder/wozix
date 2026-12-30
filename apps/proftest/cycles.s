; PROFTEST -- routines with analytically known cycle counts, used to
; validate the profiler (internal/prof) against MAME's W65C02 timing.
;
; Each t_* routine is called once by JSR from main. Its EXCLUSIVE (flat)
; cycles = its own instructions including the final RTS (the caller's JSR
; is charged to the caller). Expected values (W65C02S datasheet timing):
;
;   t_loop    LDX #10 (2) + 10*DEX (20) + 9*BNE taken (27) + BNE not
;             taken (2) + RTS (6)                                   =  57
;   t_absx    LDX #$10 (2) + LDA $21F8,X -> $2208 crosses (4+1=5)
;             + LDX #$01 (2) + LDA $2300,X no cross (4) + RTS (6)   =  19
;   t_rmw     LDX #0 (2) + INC $2400,X (7, always on 65C02)
;             + ASL $2400,X no cross (6) + LDX #$FF (2)
;             + ASL $2401,X -> $2500 crosses (6+1=7) + RTS (6)      =  30
;   t_dec     SED (2) CLC (2) LDA #$09 (2) ADC #$01 decimal (2+1=3)
;             CLD (2) RTS (6)                                       =  17
;   t_brx     LDA #0 (2) + BEQ from $22FE to $2302: taken, crosses
;             a page (2+1+1=4) + RTS (6)                            =  12
;   t_zpy     LDY #$FF (2) + LDA ($80),Y with ($80)=$2380 -> $247F
;             crosses (5+1=6) + RTS (6)                             =  14
;   t_outer   JSR t_leaf (6) + RTS (6) = 12 exclusive; t_leaf NOP (2)
;             + RTS (6) = 8; t_outer inclusive = 20
;   t_shift   LDX #0 (2) + LSR/ROL/ROR $2400,X, no page cross (6 each per
;             the datasheet) + RTS (6)                              =  26
;   t_aux     context check: with 80STORE+PAGE2, $0400-$07FF is aux
;             memory; a routine copied to $0600 in RAMWorks bank 3 must
;             profile as aux.b03:$0600 with LDA # (2) + RTS (6) = 8 flat
;   t_irq     structural check only: a Mockingboard VIA T1 one-shot
;             interrupt lands inside a busy loop; the profile must show
;             one interrupt and attribute the handler to class "irq".
;
; Placement is fixed by apps/proftest/proftest.cfg so page crossings are
; deliberate. Assembled for the 65SC02 baseline (no Rockwell/WDC extras).

        .setcpu "65SC02"
        .include "../common/a2.inc"

VIA      = $C400                ; Mockingboard VIA1, slot 4
T1CL     = VIA+4
T1CH     = VIA+5
ACR      = VIA+11
IFR      = VIA+13
IER      = VIA+14
IRQVEC   = $03FE                ; enhanced IIe ROM jumps here for IRQs

        .segment "CODE"
main:   lda #1                  ; timing mark: profile window opens here
        sta MBOX_MARK
        lda #$80                ; ($80) -> $2380 for t_zpy
        sta $80
        lda #$23
        sta $81
        jsr t_loop
        jsr t_absx
        jsr t_rmw
        jsr t_dec
        jsr t_brx
        jsr t_zpy
        jsr t_outer
        jsr t_shift
        jsr t_aux
        jsr t_irq
        lda #2                  ; timing mark: window closes
        sta MBOX_MARK
        jmp finish

; ---- shift/rotate abs,X without a page crossing -------------------------
t_shift: ldx #0
        lsr $2400,x
        rol $2400,x
        ror $2400,x
        rts

; ---- code in an aux bank ------------------------------------------------
RWBANK   = $C073
t_aux:  lda #3
        sta RWBANK              ; RAMWorks bank 3
        sta $C001               ; 80STORE on
        sta $C055               ; PAGE2: $0400-$07FF -> aux
        ldx #auxlen-1
@c:     lda auxcode,x
        sta $0600,x
        dex
        bpl @c
        jsr $0600               ; executes from aux bank 3
        sta $C054               ; PAGE1
        sta $C000               ; 80STORE off
        stz RWBANK              ; back to bank 0
        rts
auxcode:
        lda #$42
        rts
auxlen = * - auxcode

; ---- interrupt check -------------------------------------------------
t_irq:  sei
        lda #<handler
        sta IRQVEC
        lda #>handler
        sta IRQVEC+1
        lda #$00                ; T1 one-shot, PB7 off
        sta ACR
        lda #$7F
        sta IER                 ; disable all VIA interrupts
        lda #$C0
        sta IER                 ; enable T1
        stz irqhit
        lda #$00                ; T1 = $0200 cycles
        sta T1CL
        lda #$02
        sta T1CH                ; starts the timer
        cli
@spin:  lda irqhit
        beq @spin
        sei
        lda #$7F
        sta IER
        rts

handler:
        lda T1CL                ; clears the T1 interrupt flag
        lda #1
        sta irqhit
        rti

; ---- result mailbox ----------------------------------------------------
finish: ldx #0
@m:     lda mbdata,x
        sta MBOX,x
        inx
        cpx #mbdata_len
        bne @m
@w:     bra @w

        .segment "RODATA"
mbdata: .byte "A2LB", 2, 0, 0, 1, "PROFTEST"
mbdata_len = * - mbdata

        .segment "BSS"
irqhit: .res 1

; ---- fixed-placement routines --------------------------------------------
        .segment "TLOOP"        ; $2100
t_loop: ldx #10
@l:     dex
        bne @l
        rts

        .segment "TABSX"        ; $2140
t_absx: ldx #$10
        lda $21F8,x             ; $2208: crosses $21 -> $22
        ldx #$01
        lda $2300,x             ; $2301: same page
        rts

        .segment "TRMW"         ; $2180
t_rmw:  ldx #0
        inc $2400,x
        asl $2400,x
        ldx #$FF
        asl $2401,x             ; $2500: crosses
        rts

        .segment "TDEC"         ; $21C0
t_dec:  sed
        clc
        lda #$09
        adc #$01
        cld
        rts

        .segment "TBRX"         ; $22FA
t_brx:  lda #0                  ; $22FA
        beq @tgt                ; $22FC, next PC $22FE, target $2302
        nop                     ; $22FE-$2301 skipped
        nop
        nop
        nop
@tgt:   rts                     ; $2302

        .segment "TZPY"         ; $2320
t_zpy:  ldy #$FF
        lda ($80),y
        rts

        .segment "TNEST"        ; $2340
t_outer: jsr t_leaf
        rts
t_leaf: nop
        rts
