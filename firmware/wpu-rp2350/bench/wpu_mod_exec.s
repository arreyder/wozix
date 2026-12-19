; A2-1870 (GH16/#17): 65C02 guest-side module-exec smoke.
;
; Drives one framed WSP EXEC of a wpu-pack module through the validated
; $C080 + (slot << 4) window seam (slot 5 => $C0D0), fail-closed: bounded
; TXFREE polls, response length cap, CRC-16/CCITT-FALSE verification of the
; response, and a status byte the harness asserts.
;
; Params at $0010 (host-seeded): magic $71, module id LE32 @ $11,
; in_len LE16 @ $15, seq @ $17.  Input bytes at $2000 (host-seeded).
; Request capture at $2100 (dumped by the harness).  Response copy $2180.
;
; Modeled card (a2emu65 has no dynamic device): the framed register window
; is $C0D0..$C0DF (ID0/ID1/ABI/STATUS/CTRL/TX/RX/RXCNT/TXFREE) and the
; canned response frame is seeded in the slot-5 card page $C500..; the
; client reads that modeled RX FIFO after RXCNT.  The register-level RX
; path is host-verified by the loopback/USB-CDC suites; this run proves the
; 65C02 request encode, window I/O and response verification cycle cost.
;
; Results at $0020:  +0 status (0 ok; $E1 magic, $E2 TX timeout,
;                   $E3 short response, $E4 bad response CRC,
;                   $E5 bad response type/seq/status, $E6 no card)
;                   +1 request length, +2 request CRC16 LE,
;                   +4 result u32 LE, +8 response length, +9 response CRC ok
;
        .setcpu "65C02"
FRAME   = $2100
RSP     = $2180
WPU     = $C0D0
FIFO    = $C500
RS      = $20

        .segment "CODE"
        .export start, done

start:
        LDA $10
        CMP #$71
        BEQ magic_ok
        LDA #$E1
        STA RS
        JMP done
magic_ok:
        LDA WPU                  ; ID0 'W'
        CMP #$57
        BEQ id0_ok
        JMP no_dev
id0_ok:
        LDA WPU+1                ; ID1 'P'
        CMP #$50
        BEQ build
no_dev:
        LDA #$E6
        STA RS
        JMP done

build:
        LDX #$00
        LDA #$57
        STA FRAME,X
        INX
        LDA #$50
        STA FRAME,X
        INX
        LDA #$01                 ; wire version
        STA FRAME,X
        INX
        LDA #$23                 ; EXEC
        STA FRAME,X
        INX
        LDA $17                  ; seq
        STA FRAME,X
        INX
        LDA #$00                 ; status
        STA FRAME,X
        INX
        CLC                      ; payload len = 8 + in_len
        LDA $15
        ADC #$08
        STA FRAME,X
        INX
        LDA $16
        ADC #$00
        STA FRAME,X
        INX
        LDY #$00                 ; module id LE32
idloop:
        LDA $11,Y
        STA FRAME,X
        INX
        INY
        CPY #$04
        BNE idloop
        LDA $15                  ; in_len LE16
        STA FRAME,X
        INX
        LDA $16
        STA FRAME,X
        INX
        LDA #$00                 ; out_len 0
        STA FRAME,X
        INX
        STA FRAME,X
        INX
        LDY #$00                 ; copy the input window
inloop:
        CPY $15
        BEQ indone
        LDA $2000,Y
        STA FRAME,X
        INX
        INY
        JMP inloop
indone:
        STX $F6                  ; header+payload length
        LDA #$FF
        STA $F2
        STA $F3
        LDY #$00
crcloop:
        CPY $F6
        BEQ crcdone
        LDA FRAME,Y
        JSR crc_byte
        INY
        JMP crcloop
crcdone:
        LDX $F6
        LDA $F2
        STA FRAME,X
        INX
        LDA $F3
        STA FRAME,X
        INX
        STX $F6                  ; total request length
        LDA $F6
        STA RS+1
        LDA $F2
        STA RS+2
        LDA $F3
        STA RS+3

        LDY #$00                 ; emit the request through TX
emit:
        CPY $F6
        BEQ emitted
        LDA FRAME,Y
        JSR tx_byte
        INY
        JMP emit
emitted:
        LDA WPU+8                ; RXCNT
        BNE rsp_have
        JMP short_rsp
rsp_have:
        CMP #$21
        BCC rsp_ok
        JMP short_rsp
rsp_ok:
        STA $F7
        STA RS+8
        LDY #$00                 ; copy the modeled RX FIFO
copyrsp:
        CPY $F7
        BEQ rsp_copied
        LDA FIFO,Y
        STA RSP,Y
        INY
        JMP copyrsp
rsp_copied:
        LDA #$FF
        STA $F2
        STA $F3
        LDA $F7
        SEC
        SBC #$02
        BCC short_rsp
        STA $F8                  ; CRC-covered length
        LDY #$00
rsp_crc:
        CPY $F8
        BEQ rsp_crc_done
        LDA RSP,Y
        JSR crc_byte
        INY
        JMP rsp_crc
rsp_crc_done:
        LDX $F8
        LDA RSP,X
        CMP $F2
        BNE bad_crc
        INX
        LDA RSP,X
        CMP $F3
        BNE bad_crc
        LDA RSP+3                ; response type EXEC|RSP
        CMP #$A3
        BEQ type_ok
        JMP bad_type
type_ok:
        LDA RSP+4                ; seq echo
        CMP $17
        BEQ seq_ok
        JMP bad_type
seq_ok:
        LDA RSP+5                ; status OK
        BEQ st_ok
        JMP bad_type
st_ok:
        LDA RSP+8                ; result u32 LE
        STA RS+4
        LDA RSP+9
        STA RS+5
        LDA RSP+10
        STA RS+6
        LDA RSP+11
        STA RS+7
        LDA #$01
        STA RS+9
        LDA #$00
        STA RS
        JMP done

short_rsp:
        LDA #$E3
        STA RS
        JMP done
bad_crc:
        LDA #$E4
        STA RS
        JMP done
bad_type:
        LDA #$E5
        STA RS
        JMP done

tx_byte:
        STA $F9
        LDX #$00
tx_wait:
        LDA WPU+9                ; TXFREE
        BNE tx_ok
        DEX
        BNE tx_wait
        LDA #$E2
        STA RS
        JMP done
tx_ok:
        LDA $F9
        STA WPU+6                ; TX
        RTS

crc_byte:                        ; A=byte, $F2/$F3 CRC state; X clobbered
        EOR $F3
        STA $F3
        LDX #$08
cb_loop:
        ASL $F2
        ROL $F3
        BCC cb_next
        LDA $F2
        EOR #$21
        STA $F2
        LDA $F3
        EOR #$10
        STA $F3
cb_next:
        DEX
        BNE cb_loop
        RTS

done:   JMP done
