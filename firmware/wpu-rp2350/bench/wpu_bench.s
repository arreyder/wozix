; A2-1650 a2emu65 A/B driver. Params $0010: mode, N(LE16 @11), A(4 @14),
; B(4 @18), len(LE16 @1C, <=255 per run). Buffer $2000. Results $0020..27.
; MMIO window $C050 seeded by host (STATUS.READY preset).
        .setcpu "65C02"
WPU     = $C050
        .segment "CODE"
        .export start, done
start:  LDA $0010
        BEQ j_sw_mul
        CMP #1
        BEQ j_mmio_mul
        CMP #2
        BEQ j_sw_div
        CMP #3
        BEQ j_mmio_div
        CMP #4
        BEQ j_sw_crc32
        CMP #5
        BEQ j_mmio_crc32
        CMP #6
        BEQ j_sw_crc16
        JMP mmio_crc16
done:   JMP done
j_sw_mul:   JMP sw_mul
j_mmio_mul:   JMP mmio_mul
j_sw_div:   JMP sw_div
j_mmio_div:   JMP mmio_div
j_sw_crc32:   JMP sw_crc32
j_mmio_crc32:   JMP mmio_crc32
j_sw_crc16:   JMP sw_crc16

; zp: $40 AA $44 BB $48 RES/REM $4C Q $50 cnt $51 idx $52-55 crc $60 NLO $61 NHI
ndec:   LDA $60
        BEQ ndec_hi
        DEC $60
        RTS
ndec_hi:
        DEC $61
        LDA #$FF
        STA $60
        RTS
nchk:   LDA $60
        ORA $61
        RTS

sw_mul: LDA $0011
        STA $60
        LDA $0012
        STA $61
m_iter: LDA $0014
        STA $40
        LDA $0015
        STA $41
        LDA $0016
        STA $42
        LDA $0017
        STA $43
        LDA $0018
        STA $44
        LDA $0019
        STA $45
        LDA $001A
        STA $46
        LDA $001B
        STA $47
        STZ $48
        STZ $49
        STZ $4A
        STZ $4B
        LDA #32
        STA $50
m_loop: LDA $44
        AND #$01
        BEQ m_skip
        CLC
        LDA $48
        ADC $40
        STA $48
        LDA $49
        ADC $41
        STA $49
        LDA $4A
        ADC $42
        STA $4A
        LDA $4B
        ADC $43
        STA $4B
m_skip: ASL $40
        ROL $41
        ROL $42
        ROL $43
        LSR $47
        ROR $46
        ROR $45
        ROR $44
        DEC $50
        BNE m_loop
        LDA $48
        STA $0020
        LDA $49
        STA $0021
        LDA $4A
        STA $0022
        LDA $4B
        STA $0023
        JSR ndec
        JSR nchk
        BNE m_iter_back
        JMP done
m_iter_back: JMP m_iter

sw_div: LDA $0011
        STA $60
        LDA $0012
        STA $61
d_iter: LDA $0014
        STA $40
        LDA $0015
        STA $41
        LDA $0016
        STA $42
        LDA $0017
        STA $43
        LDA $0018
        STA $44
        LDA $0019
        STA $45
        LDA $001A
        STA $46
        LDA $001B
        STA $47
        STZ $48
        STZ $49
        STZ $4A
        STZ $4B
        STZ $4C
        STZ $4D
        STZ $4E
        STZ $4F
        LDA #32
        STA $50
d_loop: ASL $40
        ROL $41
        ROL $42
        ROL $43
        LDA $48
        ROL A
        STA $48
        ROL $49
        ROL $4A
        ROL $4B
        ASL $4C
        ROL $4D
        ROL $4E
        ROL $4F
        SEC
        LDA $48
        SBC $44
        STA $48
        LDA $49
        SBC $45
        STA $49
        LDA $4A
        SBC $46
        STA $4A
        LDA $4B
        SBC $47
        STA $4B
        BCS d_keep
        CLC
        LDA $48
        ADC $44
        STA $48
        LDA $49
        ADC $45
        STA $49
        LDA $4A
        ADC $46
        STA $4A
        LDA $4B
        ADC $47
        STA $4B
        JMP d_next
d_keep: INC $4C
d_next: DEC $50
        BNE d_loop
        LDA $4C
        STA $0020
        LDA $4D
        STA $0021
        LDA $4E
        STA $0022
        LDA $4F
        STA $0023
        LDA $48
        STA $0024
        LDA $49
        STA $0025
        LDA $4A
        STA $0026
        LDA $4B
        STA $0027
        JSR ndec
        JSR nchk
        BNE d_iter_back
        JMP done
d_iter_back: JMP d_iter

sw_crc32:
        LDA $0011
        STA $60
        LDA $0012
        STA $61
c32_iter:
        LDA #$FF
        STA $48
        LDA #$FF
        STA $49
        LDA #$FF
        STA $4A
        LDA #$FF
        STA $4B
        STZ $51
c32_loop:
        LDY $51
        LDA $2000,Y
        EOR $48
        STA $57
        STZ $58
        ASL $57
        ROL $58
        ASL $57
        ROL $58
        CLC
        LDA $57
        ADC #<crc32tab
        STA $57
        LDA $58
        ADC #>crc32tab
        STA $58
        LDA $49
        STA $48
        LDA $4A
        STA $49
        LDA $4B
        STA $4A
        STZ $4B
        LDY #0
        LDA ($57),Y
        EOR $48
        STA $48
        LDY #1
        LDA ($57),Y
        EOR $49
        STA $49
        LDY #2
        LDA ($57),Y
        EOR $4A
        STA $4A
        LDY #3
        LDA ($57),Y
        EOR $4B
        STA $4B
        INC $51
        LDA $51
        CMP $001C
        BNE c32_loop
        LDA $48
        EOR #$FF
        STA $0020
        LDA $49
        EOR #$FF
        STA $0021
        LDA $4A
        EOR #$FF
        STA $0022
        LDA $4B
        EOR #$FF
        STA $0023
        JSR ndec
        JSR nchk
        BNE c32_iter_back
        JMP done
c32_iter_back: JMP c32_iter

sw_crc16:
        LDA $0011
        STA $60
        LDA $0012
        STA $61
c16_iter:
        LDA #$FF
        STA $53
        LDA #$FF
        STA $52
        STZ $51
c16_loop:
        LDY $51
        LDA $2000,Y
        EOR $53
        STA $57
        STZ $58
        ASL $57
        ROL $58
        CLC
        LDA $57
        ADC #<crc16tab
        STA $57
        LDA $58
        ADC #>crc16tab
        STA $58
        LDA $52
        STA $53
        STZ $52
        LDY #0
        LDA ($57),Y
        EOR $52
        STA $52
        LDY #1
        LDA ($57),Y
        EOR $53
        STA $53
        INC $51
        LDA $51
        CMP $001C
        BNE c16_loop
        LDA $52
        STA $0020
        LDA $53
        STA $0021
        JSR ndec
        JSR nchk
        BNE c16_iter_back
        JMP done
c16_iter_back: JMP c16_iter

mmio_op:
        STA WPU+2
mmio_poll:
        LDA WPU+1
        BPL mmio_poll
        RTS

mmio_mul:
        LDA $0011
        STA $60
        LDA $0012
        STA $61
mm_iter:
        LDX #0
mm_s1:  LDA $0014,X
        STA WPU+4,X
        INX
        CPX #8
        BNE mm_s1
        LDA #$81
        JSR mmio_op
        LDX #0
mm_l1:  LDA WPU+12,X
        STA $0020,X
        INX
        CPX #4
        BNE mm_l1
        JSR ndec
        JSR nchk
        BNE mm_iter_back
        JMP done
mm_iter_back: JMP mm_iter

mmio_div:
        LDA $0011
        STA $60
        LDA $0012
        STA $61
md_iter:
        LDX #0
md_s1:  LDA $0014,X
        STA WPU+4,X
        INX
        CPX #8
        BNE md_s1
        LDA #$82
        JSR mmio_op
        LDX #0
md_l1:  LDA WPU+12,X
        STA $0020,X
        LDA WPU+8,X
        STA $0024,X
        INX
        CPX #4
        BNE md_l1
        JSR ndec
        JSR nchk
        BNE md_iter_back
        JMP done
md_iter_back: JMP md_iter

mmio_crc32:
        LDA $0011
        STA $60
        LDA $0012
        STA $61
mc32_iter:
        LDA #$84
        JSR mmio_op
        LDX #0
mc32_loop:
        LDA $2000,X
        STA WPU+3
        INX
        CPX $001C
        BNE mc32_loop
        LDA #$85
        JSR mmio_op
        LDX #0
mc32_l1:
        LDA WPU+12,X
        STA $0020,X
        INX
        CPX #4
        BNE mc32_l1
        JSR ndec
        JSR nchk
        BNE mc32_iter_back
        JMP done
mc32_iter_back: JMP mc32_iter

mmio_crc16:
        LDA $0011
        STA $60
        LDA $0012
        STA $61
mc16_iter:
        LDA #$83
        JSR mmio_op
        LDX #0
mc16_loop:
        LDA $2000,X
        STA WPU+3
        INX
        CPX $001C
        BNE mc16_loop
        LDA #$85
        JSR mmio_op
        LDA WPU+12
        STA $0020
        LDA WPU+13
        STA $0021
        JSR ndec
        JSR nchk
        BNE mc16_iter_back
        JMP done
mc16_iter_back: JMP mc16_iter

        .segment "CODE"
crc32tab: .include "crc32tab.inc"
crc16tab: .include "crc16tab.inc"
