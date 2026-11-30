; DHRVIEW -- display an embedded ii-pix double hi-res image (16 KiB: 8 KiB
; aux then 8 KiB main, page-relative) on DHGR page 2.
;
; The image is linked straight after the code (~$2080). Copy order matters:
;   1. aux half  (img .. img+$1FFF)       -> aux  $4000-$5FFF   (RAMWRT on)
;   2. main half (img+$2000 .. +$3FFF)    -> main $4000-$5FFF
; Step 2 moves data DOWN (dst $4000 < src ~$4080), so a forward copy is safe,
; but it overwrites main $4000-$407F, which step 1 reads as aux source -- hence
; aux first. Assemble with: --bin-include-dir <dir containing IMAGE.DHR>

        .setcpu "65SC02"   ; base CMOS: no Rockwell bit ops, no WAI/STP (NCR/GTE enhancement-kit 65C02s lack them)
        .include "../common/a2.inc"

RAMWRTOFF = $C004
RAMWRTON  = $C005

        .zeropage
src:    .res 2
dst:    .res 2

        .segment "CODE"
start:  sta CLR80STORE
        lda #<img               ; 1. aux half
        ldx #>img
        jsr setsrc
        sta RAMWRTON
        jsr copy8k
        sta RAMWRTOFF
        lda #<(img + $2000)     ; 2. main half
        ldx #>(img + $2000)
        jsr setsrc
        jsr copy8k

        sta TXTCLR
        sta MIXCLR
        sta HIRES
        sta SET80VID
        sta SETAN3
        sta HISCR
        jsr mbox_done
        sta KBDSTRB
@w:     lda KBD
        bpl @w
        sta CLRAN3
        sta CLR80VID
        sta TXTSET
        sta LOWSCR
        jmp wait_quit

setsrc: sta src
        stx src+1
        stz dst
        lda #$40
        sta dst+1
        rts

; copy 32 pages from (src) to (dst); writes honour RAMWRT, reads are main
copy8k: ldx #32
        ldy #0
@l:     lda (src),y
        sta (dst),y
        iny
        bne @l
        inc src+1
        inc dst+1
        dex
        bne @l
        rts

        .include "../common/progutil.inc"

        .segment "RODATA"
mbdata: .byte "A2LB", 2, 0, 0, 1, "DHRVIEW"
mbdata_len = * - mbdata
img:    .incbin "IMAGE.DHR"
