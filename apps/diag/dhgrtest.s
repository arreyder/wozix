; DHGRTEST -- diskless Double Hi-Res (DHGR) Rev A / Rev B commissioning
; diagnostic.  Pure NMOS 6502 (ca65 --cpu 6502), no 65C02-only opcodes, so it
; runs identically on a stock Rev A/B IIe (NMOS 6502) and an enhanced IIe
; (W65C02S).  Standalone: zero ProDOS / maux dependency, no MLI, no ZP outside
; $06-$1F.
;
; Assemble:  ca65 --cpu 6502 -o dhgrtest.o apps/diag/dhgrtest.s
; Link:      ld65 -C apps/diag/dhgrtest.cfg -o dhgrtest.bin dhgrtest.o
; Load:      the raw image is loaded at $4000 (HGR/DHGR page-2 workspace) and
;            entered with Applesoft CALL 16384 or A2MON "4000G".  The display
;            page is page 1 ($2000-$3FFF); the code lives at $4000+ and never
;            overlaps it.
;
; Behaviour:
;   1. Announce itself in the 16-byte test mailbox at $0300.
;   2. Fill Aux Page 1 ($2000-$3FFF) with a deterministic 16-colour DHGR bar
;      pattern plus a 560-px alternating monochrome stripe band in the top 24
;      rows; write/read-back sentinel $5A at off-screen $3FF8 to prove the
;      aux bank responds. HIRES goes on BEFORE 80STORE/PAGE2, or the Apple
;      IIe MMU steers the fill into Main RAM instead of Aux.
;   3. Repeat for Main Page 1 ($2000-$3FFF) with sentinel $A5; then
;      re-verify under HISCR/LOWSCR that Aux still holds $5A while Main
;      holds $A5 (proving true bank separation, recorded in MBOX+9).
;   4. Switch on DHGR (80COL + TXTCLR + MIXCLR + AN3 low, PAGE2OFF).
;   5. Wait for a key, clear the strobe, restore 40-column text, RTS.
;
; See docs/hardware/dhgr-rev-a-b.md for the Rev A vs Rev B procedure.

        .setcpu "6502"

; --- Video / memory soft switches (write unless noted) ---
CLR80STORE = $C000      ; W: PAGE2 selects page, not aux/main
SET80STORE = $C001      ; W: 80STORE on
SET80VID   = $C00D      ; W: 80-column mode on
CLR80VID   = $C00C      ; W: 80-column mode off
TXTCLR     = $C050      ; W: graphics
TXTSET     = $C051      ; W: text
MIXCLR     = $C052      ; W: full screen
LOWSCR     = $C054      ; W: page 1 (main with 80STORE on)
HISCR      = $C055      ; W: page 2 (aux with 80STORE on)
HIRES      = $C057      ; W: hi-res
AN3DHGR    = $C05E      ; W: AN3 low  -> double hi-res when 80VID+HIRES
AN3HGR     = $C05F      ; W: AN3 high -> ordinary hi-res

; --- Keyboard / ROM identity ---
KBD        = $C000      ; R: key (bit 7 = strobe)
KBDSTRB    = $C010      ; R/W: clear strobe
ROMID      = $FBB3      ; R: IIe model identifier byte
ROMREV     = $FBC0      ; R: ROM revision byte

; --- Test mailbox (docs/architecture/test-mailbox.md) ---
MBOX       = $0300

PAGE1      = $2000      ; HGR/DHGR page 1 (both banks span $2000-$3FFF)
SENTINEL   = $3FF8      ; past row 191 ($3FD0-$3FF7): no HGR row addresses
                        ; it, so the write/read proof is invisible on both
                        ; banks (a per-bank value proves true separation)
STRIPEROWS = 24         ; top rows rendered as the monochrome stripe band

        .zeropage
rowptr: .res 2
row:    .res 1
grp:    .res 1
cidx:   .res 1
ph:     .res 1          ; bank phase: 0 = aux, 1 = main

        .segment "CODE"
start:
        ; ---- 1. announce in the mailbox ----
        lda #$44                 ; 'D'
        sta MBOX+0
        lda #$48                 ; 'H'
        sta MBOX+1
        lda #$47                 ; 'G'
        sta MBOX+2
        lda #$52                 ; 'R'
        sta MBOX+3
        lda ROMID
        sta MBOX+4               ; $FBB3 model identifier
        lda ROMREV
        sta MBOX+5               ; $FBC0 ROM revision
        lda #0
        sta MBOX+6               ; aux write/verify flag
        sta MBOX+7               ; main write/verify flag
        sta MBOX+8               ; 0 = filling, 1 = displayed & waiting
        sta MBOX+9               ; 0 = untested, 1 = aux/main split proven

        ; ---- 2. fill Aux Page 1 ----
        sta HIRES                ; hi-res FIRST: the MMU steers $2000-$3FFF
                                 ; to Aux RAM only once HIRES is on; without
                                 ; this the fill below would land in Main
        sta SET80STORE           ; 80STORE on
        sta HISCR                ; PAGE2ON -> $2000-$3FFF addresses aux
        lda #0
        sta ph
        jsr fill_page
        lda #$5A               ; aux bank gets its own sentinel value
        jsr verify_bank
        bcs @auxbad
        lda #1
        sta MBOX+6
@auxbad:

        ; ---- 3. fill Main Page 1 ----
        sta LOWSCR               ; PAGE2OFF -> $2000-$3FFF addresses main
        lda #1
        sta ph
        jsr fill_page
        lda #$A5               ; main bank gets its own sentinel value
        jsr verify_bank
        bcs @mainbad
        lda #1
        sta MBOX+7
@mainbad:
        ; ---- 3b. re-verify bank separation (still under 80STORE) ----
        sta HISCR               ; select aux ...
        lda SENTINEL
        cmp #$5A                ; ... aux must still hold its value ...
        bne @nosplit
        sta LOWSCR              ; ... select main ...
        lda SENTINEL
        cmp #$A5                ; ... main must still hold its value
        bne @nosplit
        lda #1
        sta MBOX+9              ; aux/main split proven (no aliasing)
@nosplit:
        sta CLR80STORE           ; 80STORE off

        ; ---- 4. activate DHGR on page 1 ----
        sta SET80VID             ; 80-column on
        sta TXTCLR               ; graphics
        sta MIXCLR               ; full screen
        sta AN3DHGR              ; AN3 low -> DHGR (HIRES already on)
        sta LOWSCR               ; page 1

        lda #1
        sta MBOX+8               ; displayed & waiting

        ; ---- 5. wait for a key, then restore text ----
        sta KBDSTRB
@wait:  lda KBD
        bpl @wait
        sta KBDSTRB

        sta AN3HGR               ; back to ordinary hi-res setting
        sta LOWSCR               ; page 1
        sta TXTSET               ; text
        sta CLR80STORE           ; 40/80-store off
        sta CLR80VID             ; 40 columns
        rts

; ---------------------------------------------------------------------------
; fill_page: render the bar pattern / stripe band into the selected bank.
; ph (0 = aux, 1 = main) selects which byte of each 4-byte colour group lands
; in the even and odd on-row positions.  Fills all 192 rows of page 1.
fill_page:
        lda #0
        sta row
@row:   lda row
        jsr row_addr             ; -> rowptr = $2000 + row offset
        lda row
        cmp #STRIPEROWS
        bcs @bars

        ; --- monochrome stripe band: alternates per display byte ---
        lda ph
        beq @st_aux
        lda #$7F                 ; main bytes: lit
        jmp @st_go
@st_aux:lda #$00                 ; aux bytes: dark
@st_go: ldy #0
@st_l:  sta (rowptr),y
        iny
        cpy #40
        bne @st_l
        jmp @next

        ; --- 16-colour bars: 20 four-byte groups per row ---
@bars:  lda #0
        sta grp
@grp:   lda grp
        asl a
        asl a                    ; grp*4
        ldx #0
@div:   cmp #5                   ; colour = (grp*4)/5, 0..15
        bcc @got
        sbc #5
        inx
        jmp @div
@got:   txa
        asl a
        asl a
        sta cidx                 ; cidx = colour*4
        lda grp
        asl a
        tay                      ; Y = 2*grp
        lda cidx
        clc
        adc ph
        tax
        lda pat,x                ; even on-row byte
        sta (rowptr),y
        iny
        lda cidx
        clc
        adc ph
        clc
        adc #2
        tax
        lda pat,x                ; odd on-row byte
        sta (rowptr),y
        inc grp
        lda grp
        cmp #20
        bne @grp
@next:  inc row
        lda row
        cmp #192
        bne @row
        rts

; ---------------------------------------------------------------------------
; verify_bank: A = expected sentinel. Write/read-back SENTINEL in the
; currently selected bank. Carry clear = match; carry set = mismatch.
; A is preserved.
verify_bank:
        sta SENTINEL
        cmp SENTINEL
        bne @bad
        clc
        rts
@bad:   sec
        rts

; ---------------------------------------------------------------------------
; row_addr: A = row 0..191 -> rowptr = $2000 + HGR row offset (page 1).
; Same layout as apps/common/hgrrow.inc but with the page-1 high nibble.
; Clobbers A; preserves X, Y.
row_addr:
        pha
        and #$07
        asl a
        asl a
        ora #$20                 ; page 1 ($2000)
        sta rowptr+1
        pla
        pha
        lsr a
        lsr a
        lsr a
        and #$07
        lsr a                    ; C = bit 0, A = bits 1-2
        ora rowptr+1
        sta rowptr+1
        lda #0
        ror a                    ; bit 0 -> bit 7
        sta rowptr
        pla
        and #$C0                 ; rows 64-127 and 128-191 add +40/+80
        beq @done
        cmp #$40
        beq @p40
        lda rowptr
        clc
        adc #80
        sta rowptr
        rts
@p40:   lda rowptr
        clc
        adc #40
        sta rowptr
@done:  rts

        .segment "RODATA"
; Canonical 16-colour DHGR groups (Apple IIe Technical Reference; same order as
; apps/video/dhgr.s and ii-pix): four bytes = aux0, main0, aux1, main1.
pat:    .byte $00,$00,$00,$00   ; colour  0 black
        .byte $08,$11,$22,$44   ; colour  1 magenta
        .byte $44,$08,$11,$22   ; colour  2 brown
        .byte $4C,$19,$33,$66   ; colour  3 orange
        .byte $22,$44,$08,$11   ; colour  4 dark green
        .byte $2A,$55,$2A,$55   ; colour  5 grey 1
        .byte $66,$4C,$19,$33   ; colour  6 green
        .byte $6E,$5D,$3B,$77   ; colour  7 yellow
        .byte $11,$22,$44,$08   ; colour  8 dark blue
        .byte $19,$33,$66,$4C   ; colour  9 purple
        .byte $55,$2A,$55,$2A   ; colour 10 grey 2
        .byte $5D,$3B,$77,$6E   ; colour 11 pink
        .byte $33,$66,$4C,$19   ; colour 12 medium blue
        .byte $3B,$77,$6E,$5D   ; colour 13 light blue
        .byte $77,$6E,$5D,$3B   ; colour 14 aqua
        .byte $7F,$7F,$7F,$7F   ; colour 15 white
