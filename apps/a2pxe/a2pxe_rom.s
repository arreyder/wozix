; A2PXE -- 2 KiB Super Serial Card serial-PXE auto-boot ROM (pure NMOS 6502).
;
; Maps at $C800-$CFFF. The slot page $CF00-$CFFF (offsets $700-$7FF) is the
; card's $Cn00 ROM: $Cn00 = JMP $C820, the classic Apple II autostart
; signature $Cn01=$20, $Cn03=$00, $Cn05=$03, $Cn07=$00, and $CnFF=$00.
;
; On boot it discovers its slot dynamically (JSR $FF58 / TSX / LDA $0101,X),
; inits the SY6551 to 9600 8N1, sends "A2PXE1\r\n", waits up to ~2 s for a
; framed image, verifies CRC-16/CCITT-FALSE, replies OK/ERR, deselects the
; expansion ROM (BIT $CFFF) and JMPs to the entry (or falls back to Applesoft).
;
; Wire frame (host -> card): magic "PX01" | load(2 LE) | len(2 LE) |
; entry(2 LE) | payload[len] | crc16(2, big-endian, over magic..payload).
        .setcpu "6502"

ZP      = $00
slotx   = ZP+0          ; slot * $10 (ACIA register index)
crclo   = ZP+1
crchi   = ZP+2
tmo0    = ZP+3
tmo1    = ZP+4
tmo2    = ZP+5
lenlo   = ZP+6
lenhi   = ZP+7
entrylo = ZP+8
entryhi = ZP+9
hc      = ZP+10         ; header byte counter

RXBUF   = $0800         ; payload staging page (main RAM)
hdrmag  = $0880         ; 10-byte frame header
crctmp  = $0890
jmpvec  = $0891

        .segment "HEADER"
        .byte "A2PXE"

        .segment "CODE"
boot:   jsr $FF58       ; classic slot-in-ROM discovery: return addr = $Cnxx
        tsx
        lda $0101,x
        and #$F0
        sta slotx
        tax
        lda #$1E        ; CONTROL: 9600 baud, 8N1, internal clock, RTS low
        sta $C08B,x
        lda #$0B        ; COMMAND: DTR on, RX IRQ off, RTS low, no echo
        sta $C08A,x
        lda $C088,x     ; drain any stale byte
        lda $C088,x

        ldx slotx       ; send the A2PXE boot ping
        ldy #0
bping:  lda pingmsg,y
        beq bpoll0
        jsr txbyte
        iny
        bne bping
bpoll0: lda #$FF        ; ~2 s timeout counters
        sta tmo0
        sta tmo1
        sta tmo2
bpoll:  ldx slotx
        lda $C089,x     ; STATUS
        and #$08        ; RDRF
        beq @noH
        jmp hdr         ; first byte of the frame
@noH:
        lda $C000
        bpl @noK
        jmp fail        ; any key (ESC) aborts
@noK:
        dec tmo0
        bne bpoll
        dec tmo1
        bne bpoll
        dec tmo2
        bne bpoll
        jmp fail        ; ~2 s elapsed with no response

; Receive the 10-byte header into crclo..: magic(4) load(2) len(2) entry(2).
hdr:    lda #0
        sta crclo
        sta crchi
        lda #$FF
        sta crclo
        sta crchi       ; CRC init $FFFF
        lda #10
        sta hc
        ldy #0
hrd:    jsr rxbyte
        sta hdrmag,y
        pha
        jsr crcbyte
        pla
        iny
        dec hc
        bne hrd
        lda hdrmag+6
        sta lenlo
        lda hdrmag+7
        sta lenhi
        lda hdrmag+8
        sta entrylo
        lda hdrmag+9
        sta entryhi

        lda lenhi       ; this RAM staging page holds up to 256 payload bytes
        bne fail
        ldy #0
pl:     cpy lenlo
        beq crcget
        jsr rxbyte
        sta RXBUF,y
        pha
        jsr crcbyte
        pla
        iny
        jmp pl
crcget: jsr rxbyte       ; CRC high
        sta crctmp
        jsr rxbyte       ; CRC low
        cmp crclo
        bne fail
        lda crctmp
        cmp crchi
        bne fail

        ldx slotx       ; OK
        ldy #0
okl:    lda okmsg,y
        beq launch
        jsr txbyte
        iny
        bne okl
launch: bit $CFFF       ; deselect the expansion ROM
        lda entrylo
        sta jmpvec
        lda entryhi
        sta jmpvec+1
        jmp (jmpvec)

fail:   ldx slotx
        ldy #0
errl:   lda errmsg,y
        beq failout
        jsr txbyte
        iny
        bne errl
failout: bit $CFFF      ; deselect the expansion ROM
        jmp $E000       ; warm return to Applesoft / monitor

; A = byte from the ACIA (blocks on RDRF; no timeout here, the outer poll
; bounded the wait).
rxbyte: ldx slotx
rxw:    lda $C089,x
        and #$08
        beq rxw
        lda $C088,x
        rts

; A = byte to the ACIA. Poll TDRE with a bounded fallback, then a fixed
; ~1.1 ms pacing delay (SY6551/SW2 caveat: never trust W65C51 TDRE alone).
txbyte: pha
        ldx slotx
        ldy #0
txw:    lda $C089,x
        and #$10
        bne txok
        iny
        bne txw
txok:   pla
        sta $C088,x
        ldy #0
        ldx #0
txd:    dex
        bne txd
        dey
        bne txd
        rts

; CRC-16/CCITT-FALSE: crc ^= byte<<8; 8x (crc<<1; if carry crc ^= $1021).
; A = byte; crclo/crchi updated.
crcbyte:
        eor crchi
        sta crchi
        ldx #8
crcbit: asl crclo
        rol crchi
        bcc crcnox
        lda crclo
        eor #$21
        sta crclo
        lda crchi
        eor #$10
        sta crchi
crcnox: dex
        bne crcbit
        rts

pingmsg: .byte "A2PXE1", $0D, $0A, 0
okmsg:   .byte "OK", $0D, $0A, 0
errmsg:  .byte "ERR", $0D, $0A, 0

        .segment "SLOT"
        .byte $4C, $20, $C8     ; $Cn00: JMP $C820
        .byte $00, $00, $03, $00, $00   ; $Cn01=$20 $Cn03=$00 $Cn05=$03 $Cn07=$00
        .res 247, $00           ; pad through $7FE
        .byte $00               ; $CnFF / ROM offset $7FF = $00
