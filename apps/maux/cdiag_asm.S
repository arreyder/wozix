; cdiag_asm.S -- 65C02 CPU/flag, Language Card Bank1/Bank2, and stack probes
; for apps/maux/cdiag.c. Reuses the RMW abs,X (page-crossing & non-crossing)
; and CMOS BCD ADC flag checks from Agent 1's tests/secondary-emulator/probe.s.

.text

; Buffer aligned to 256-byte page boundary so page_buf+$10 is non-crossing
; and (page_buf+$F8)+$10 = page_buf+$108 crosses a 256-byte page boundary!
.bss
.p2align 8
.globl cdiag_pagebuf
cdiag_pagebuf:
        .space  512

.text

; Helper macro: test RMW abs,X opcode (ASL=$1E, LSR=$5E, ROL=$3E, ROR=$7E,
; INC=$FE, DEC=$DE, LDA=$BD) with X=$10, initial mem=$81, A=0, C=0, V=0.
; Stores (P & $C3) into cdiag_flags[idx] and final byte into cdiag_vals[idx].
.macro test_absx opcode, base, idx
        lda     #$81
        sta     \base + $10
        lda     #0
        clc
        clv
        .byte   \opcode
        .word   \base
        php
        pla
        and     #$c3
        sta     cdiag_flags + \idx
        lda     \base + $10
        sta     cdiag_vals + \idx
.endm

.bss
.globl cdiag_flags
cdiag_flags:    .space 16
.globl cdiag_vals
cdiag_vals:     .space 16

.text

; uint8_t cdiag_cpu_probe(void)
; Runs Agent 1's 11 abs,X checks (non-crossing + page-crossing), CMOS BCD
; ADC/SBC checks, and 65C02 opcode checks (STZ, BRA, PHX/PLX, PHY/PLY,
; INC A/DEC A, BIT #imm, TSB/TRB). Returns 0 on pass, else failing step 1..15.
.globl cdiag_cpu_probe
cdiag_cpu_probe:
        ldx     #$10
        ; Non-page-crossing abs,X (cdiag_pagebuf + $10)
        test_absx $1e, cdiag_pagebuf, 0         ; ASL $81 -> $02, C=1 N=0 Z=0
        test_absx $5e, cdiag_pagebuf, 1         ; LSR $81 -> $40, C=1 N=0 Z=0
        test_absx $3e, cdiag_pagebuf, 2         ; ROL $81 -> $02, C=1 N=0 Z=0
        test_absx $7e, cdiag_pagebuf, 3         ; ROR $81 -> $40, C=1 N=0 Z=0
        ; Page-crossing abs,X (cdiag_pagebuf+$F8 + $10 = +$108; catches MAME E9)
        test_absx $1e, cdiag_pagebuf + $f8, 4   ; ASL
        test_absx $5e, cdiag_pagebuf + $f8, 5   ; LSR
        test_absx $3e, cdiag_pagebuf + $f8, 6   ; ROL
        test_absx $7e, cdiag_pagebuf + $f8, 7   ; ROR
        ; INC, DEC, LDA abs,X
        test_absx $fe, cdiag_pagebuf, 8         ; INC $81 -> $82, N=1 Z=0 C=0
        test_absx $de, cdiag_pagebuf, 9         ; DEC $81 -> $80, N=1 Z=0 C=0
        test_absx $bd, cdiag_pagebuf, 10        ; LDA $81 -> $81, N=1 Z=0 C=0

        ; CMOS BCD ADC: $49 + $51 = $00, C=1, Z=1, N=0 (NMOS leaves Z=0!)
        sei
        sed
        clc
        clv
        lda     #$49
        adc     #$51
        sta     cdiag_vals + 11
        php
        pla
        and     #$cb                            ; N, V, D, Z, C
        sta     cdiag_flags + 11
        ; CMOS BCD SBC: $50 - $25 = $25, C=1, Z=0, N=0
        sec
        lda     #$50
        sbc     #$25
        sta     cdiag_vals + 12
        php
        pla
        and     #$8b                            ; N, D, Z, C
        sta     cdiag_flags + 12
        cld
        cli

        ; 65C02 opcodes: STZ, BRA, PHX/PLX, PHY/PLY, INC A/DEC A, BIT #imm, TSB/TRB
        lda     #$5a
        sta     cdiag_pagebuf
        stz     cdiag_pagebuf
        lda     cdiag_pagebuf
        bne     .Lfail1

        bra     .Lbra_ok
        lda     #2
        rts
.Lbra_ok:
        ldx     #$3c
        ldy     #$c3
        phx
        phy
        ldx     #0
        ldy     #0
        ply
        plx
        cpx     #$3c
        bne     .Lfail3
        cpy     #$c3
        bne     .Lfail3

        lda     #$fe
        inc                             ; $FF
        inc                             ; $00
        bne     .Lfail4
        dec                             ; $FF
        cmp     #$ff
        bne     .Lfail4

        lda     #$55
        bit     #$0f                    ; BIT #imm: $55 & $0F = $05 != 0
        beq     .Lfail5
        bit     #$aa                    ; BIT #imm: $55 & $AA = $00 == 0
        bne     .Lfail5

        lda     #$0f
        sta     cdiag_pagebuf
        lda     #$f0
        tsb     cdiag_pagebuf           ; $0F | $F0 = $FF
        lda     cdiag_pagebuf
        cmp     #$ff
        bne     .Lfail6
        lda     #$0f
        trb     cdiag_pagebuf           ; $FF & ~$0F = $F0
        lda     cdiag_pagebuf
        cmp     #$f0
        bne     .Lfail6

        lda     #0
        rts
.Lfail1:
        lda     #1
        rts
.Lfail3:
        lda     #3
        rts
.Lfail4:
        lda     #4
        rts
.Lfail5:
        lda     #5
        rts
.Lfail6:
        lda     #6
        rts

; uint8_t cdiag_lc_bank_probe(uint8_t b2_val, uint8_t b1_val)
; Under maux: ONLY $C083 (LCBANK1) and $C08B (LCBANK2) may ever be touched
; (never read-ROM $C080/$C082!). Runs briefly with SEI so no IRQ restores
; $C08B mid-check, writes b2_val to Bank2 $D000 and b1_val to Bank1 $D000,
; verifies Bank2 != Bank1 isolation, restores $C08B x2 before CLI.
; Returns 0 if isolated (Bank2==b2_val && Bank1==b1_val), else nonzero.
; LLVM-MOS ABI: A = b2_val, X = b1_val.
.globl cdiag_lc_bank_probe
cdiag_lc_bank_probe:
        sta     __rc2                   ; b2_val
        stx     __rc3                   ; b1_val
        sei
        bit     $c08b                   ; ensure LCBANK2 R/W
        bit     $c08b
        lda     __rc2
        sta     $d000
        bit     $c083                   ; switch to LCBANK1 R/W
        bit     $c083
        lda     __rc3
        sta     $d000
        bit     $c08b                   ; switch back to LCBANK2 R/W
        bit     $c08b
        lda     $d000
        cmp     __rc2
        bne     .Llc_err1
        bit     $c083                   ; verify LCBANK1 retained b1_val
        bit     $c083
        lda     $d000
        cmp     __rc3
        bne     .Llc_err2
        bit     $c08b                   ; ALWAYS restore LCBANK2 before CLI!
        bit     $c08b
        cli
        lda     #0
        rts
.Llc_err1:
        bit     $c08b
        bit     $c08b
        cli
        lda     #1
        rts
.Llc_err2:
        bit     $c08b
        bit     $c08b
        cli
        lda     #2
        rts

; uint8_t cdiag_hw_sp(void)
.globl cdiag_hw_sp
cdiag_hw_sp:
        tsx
        txa
        rts

; uint16_t cdiag_sw_sp(void)
.globl cdiag_sw_sp
cdiag_sw_sp:
        lda     __rc0
        ldx     __rc1
        rts
