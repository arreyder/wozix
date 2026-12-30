; A2PXE -- 2 KiB Super Serial Card serial-PXE auto-boot ROM (pure NMOS 6502).
;
; Maps at $C800-$CFFF. The slot page $CF00-$CFFF (offsets $700-$7FF) is the
; card's $Cn00 ROM: $Cn00..$Cn07 hold the Apple II autostart signature
; ($20/$00/$03/$00 at the odd offsets) as executable load-immediate opcodes,
; $Cn08 onwards does the slot discovery, and $CnFF = $00.
;
; Wire frame (host -> card): magic "PX01" | load(2 LE) | len(2 LE) |
; entry(2 LE) | payload[len] | crc16(2, big-endian, over magic..payload).
        .setcpu "6502"

dstlo   = $06           ; destination pointer (from load_addr)
dsthi   = $07
hc      = $08           ; string index / scratch
slotx   = $09           ; slot * $10 (ACIA register index)
crclo   = $0A
crchi   = $0B
tmo1    = $0C
tmo2    = $0D
lenlo   = $0E
lenhi   = $0F
entrylo = $10           ; entry pointer (jmp (entrylo))
entryhi = $11
hdrmag  = $12           ; 10-byte frame header
crctmp  = $1C

        .segment "HEADER"
        .byte "A2PXE"

        .segment "CODE"
boot:   lda slotx
        tax
        lda #$1E        ; CONTROL: 9600 baud, 8N1, internal clock, RTS low
        sta $C08B,x
        lda #$0B        ; COMMAND: DTR on, RX IRQ off, RTS low, no echo
        sta $C08A,x
        lda $C088,x     ; drain any stale byte
        lda $C088,x

        lda #0          ; send the A2PXE boot ping
        sta hc
bping:  ldy hc
        lda pingmsg,y
        beq bpoll0
        jsr txbyte
        inc hc
        jmp bping

bpoll0: ; ~2 s timeout: 256 (tmo1) * 256 (Y) iterations * ~30 cycles/iter
        ; = 1,966,080 cycles / 1.023 MHz ~= 1.92 s. Also abort on any key.
        lda #0
        sta tmo1
bpoll:  ldy #0
bpin:   ldx slotx
        lda $C089,x     ; STATUS
        and #$08        ; RDRF
        bne hdr
        lda $C000
        bpl @nokey
        bit $C010       ; clear the keyboard strobe before aborting
        jmp failout     ; silent: no host byte ever arrived, so no ERR
@nokey: dey
        bne bpin
        dec tmo1
        bne bpoll
        jmp failout     ; silent timeout: no ERR when nothing was received

hdr:    lda #$FF        ; CRC init $FFFF
        sta crclo
        sta crchi
        ldy #0
hrd:    jsr rxbyte
        sta hdrmag,y
        jsr crcbyte
        iny
        cpy #10
        bne hrd
        lda hdrmag+0    ; validate the "PX01" magic (fail is out of branch range)
        cmp #'P'
        beq @m1
        jmp fail
@m1:    lda hdrmag+1
        cmp #'X'
        beq @m2
        jmp fail
@m2:    lda hdrmag+2
        cmp #'0'
        beq @m3
        jmp fail
@m3:    lda hdrmag+3
        cmp #'1'
        beq @m4
        jmp fail
@m4:    lda hdrmag+4    ; load_addr -> destination pointer
        sta dstlo
        lda hdrmag+5
        sta dsthi
        lda hdrmag+6    ; len -> 16-bit byte counter
        sta lenlo
        lda hdrmag+7
        sta lenhi
        lda hdrmag+8    ; entry_addr
        sta entrylo
        lda hdrmag+9
        sta entryhi
        lda lenlo
        ora lenhi
        beq fail        ; reject len == 0

        ldy #0          ; receive the payload; carry Y into dsthi on wrap
pl:     jsr rxbyte
        sta (dstlo),y
        jsr crcbyte
        iny
        bne @noy
        inc dsthi
@noy:   lda lenlo
        bne @declo
        dec lenhi
@declo: dec lenlo
        lda lenlo
        ora lenhi
        bne pl
        jsr rxbyte      ; CRC high
        sta crctmp
        jsr rxbyte      ; CRC low
        cmp crclo
        bne fail
        lda crctmp
        cmp crchi
        bne fail

        lda #0          ; OK
        sta hc
okl:    ldy hc
        lda okmsg,y
        beq launch
        jsr txbyte
        inc hc
        jmp okl
launch: ; stage BIT $CFFF + JMP entry in ZP $12 (never BIT $CFFF under our own PC)
        lda #$2C
        sta $12
        lda #$FF
        sta $13
        lda #$CF
        sta $14
        lda #$4C
        sta $15
        lda entrylo
        sta $16
        lda entryhi
        sta $17
        jmp $0012

fail:   bit $C010       ; clear the keyboard strobe, then report + fall back
        lda #0
        sta hc
errl:   ldy hc
        lda errmsg,y
        beq failout
        jsr txbyte
        inc hc
        jmp errl
failout: ; init SOFTEV/PWREDUP for a clean BASIC Ctrl-Reset, then the ZP trampoline
        lda #$03
        sta $03F2
        lda #$E0
        sta $03F3
        lda #$E0 ^ $A5  ; SETPWRC PWREDUP checksum = SOFTEV+1 EOR $A5 = $45
        sta $03F4
        lda #$2C
        sta $12
        lda #$FF
        sta $13
        lda #$CF
        sta $14
        lda #$4C
        sta $15
        lda #$00
        sta $16
        lda #$E0
        sta $17
        jmp $0012

; A = byte from the ACIA. Bounded ~1 s inter-byte timeout (256*256*~16 cycles
; / 1.023 MHz) so a mid-transfer host drop falls back instead of hanging.
rxbyte: lda #0
        sta tmo1
rxo:    lda #0
        sta tmo2
rxi:    ldx slotx
        lda $C089,x
        and #$08
        bne rxok
        dec tmo2
        bne rxi
        dec tmo1
        bne rxo
        jmp fail
rxok:   lda $C088,x
        rts

; A = byte to the ACIA. Poll TDRE with a bounded fallback, then a fixed
; pacing delay (SY6551/SW2 caveat: never trust W65C51 TDRE alone).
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
        ldy #3          ; ~1,303 cycles = ~1.27 ms at 1.023 MHz:
txo:    ldx #86         ;   per outer: LDX(2) + (85*5+2) + DEY(2) + BNE(3) = 434
txd:    dex             ;   3 outers (last BNE not taken: -1) + LDY(2) ~= 1,303 cyc,
        bne txd         ;   covering the ~1,065-cycle 10-bit 9600-baud shift time.
        dey
        bne txo
        rts

; CRC-16/CCITT-FALSE: crc ^= byte<<8; 8x (crc<<1; if carry crc ^= $1021).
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

; $Cn00 slot page: the signature is executable (LDX #$20 / LDY #$00 /
; LDX #$03 / LDX #$00) and flows straight into the slot-discovery stub.
; JSR $FF58 pushes the return address whose PCH is $Cn; LDA $0100,X reads it
; (X = SP after TSX), and 4x ASL A turns $Cn into slot*16 ($C2 -> $20).
        .segment "SLOT"
        .byte $A2, $20, $A0, $00, $A2, $03, $A2, $3C
        bit $CFFF
        jsr $FF58
        tsx
        lda $0100,x
        asl a
        asl a
        asl a
        asl a
        sta slotx
        jmp boot
        .res 228, $00
        .byte $00               ; $CnFF / ROM offset $7FF = $00
