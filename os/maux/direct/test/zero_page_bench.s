; zero_page_bench.s -- A2-1200: matched a2emu65 microbenchmark for
; PRC_ZERO_PG's 256-byte sec-21 zero page (procspawn.s -> BankCopyZ ->
; bankcopy.s BC_ZPAGE). Production entry PRC_ZERO_PG computes the page
; address (LOAD_BASE + image_len) and calls BankCopyZ with a zero length;
; the exec loader's warm-respawn path runs exactly this call on every
; respawn, which is why it is the hot zero-clear site.
;
; The fixture transcribes PRC_ZERO_PG, BankCopyZ's entry and BC_ZPAGE for
; four variants, one call per run:
;   kind 0 = baseline: the shipped 8x `sta (K_CPY_PROC),y / iny` fill
;   kind 1 = stride-64: four patched `stz abs,x` bases, X = 0..63
;   kind 2 = stride-32: eight patched `stz abs,x` bases, X = 0..31
;   kind 3 = stride-16: sixteen patched `stz abs,x` bases, X = 0..15
; The candidates patch the operand bases while RAMWRT is still main (the
; production warning: with RAMWRT=aux a patch store would land in the
; CHILD's bank, not in this code), then select the bank and fill. The
; `:haswork` copy path (len != 0) is never entered; it is a trap.
; The host preloads bank 59 with a pattern, runs one kind, then checks the
; 256 bytes at dest are zero and every guard byte survived.
;
; Parameters (host --load main:0x0010:params.bin, 4 bytes):
;   $10 kind, $12/$13 image length (dest = $0800 + len), $17 bank (59)
;   $16 records the call returned (host checks it)
;
; Provenance: scripts/bench-zero-page.py byte-compares the fixture's
; baseline body with the built kernel listing, and (after the patch is
; installed) the candidate body with the patched listing.

BENCH_KIND   = $10
BENCH_LEN    = $12
BENCH_MARK   = $16
BENCH_BANK   = $17

BC_KIND_BANK = 1
K_BC_DSTKIND = $2BC0
K_BC_DSTADDR = $2BC1
K_BC_DSTBANK = $2BC3
K_BC_LEN     = $2BC4
K_BC_ERR     = $2BC7
K_BC_SAVE80  = $2BC8
K_BC_SAVEP2  = $2BC9
K_BC_SAVEHI  = $2BCA
K_BC_ZPAGE   = $2BCB
K_CPY_PROC   = $F7
PRC_CHLD_BANK = $2E69
PRC_LOADADR   = $2EE8
PRC_IMAGE_LEN = $2E66
BANKSEL      = $C073
RAMWRTAUX    = $C005
RAMWRTMAIN   = $C004
CLR80STORE   = $C000
SET80STORE   = $C001
RD80STORE    = $C018
RDPAGE2      = $C01C
RDHIRES      = $C01D
HALT         = $0F00

        .segment "CODE"

start:
        sei
        ldx   #$FF
        txs
        stz   BENCH_MARK
        lda   #>$0800
        sta   PRC_LOADADR+1
        stz   PRC_LOADADR
        lda   BENCH_LEN
        sta   PRC_IMAGE_LEN
        lda   BENCH_LEN+1
        sta   PRC_IMAGE_LEN+1
        lda   BENCH_BANK
        sta   PRC_CHLD_BANK
        ldx   BENCH_KIND
        beq   @base
        cpx   #1
        beq   @c64
        cpx   #2
        beq   @c32
        jsr   zero_pg_c16_entry
        bra   @done
@c64:
        jsr   zero_pg_c64_entry
        bra   @done
@c32:
        jsr   zero_pg_c32_entry
        bra   @done
@base:
        jsr   zero_pg_base_entry
@done:
        lda   #$A5
        sta   BENCH_MARK
        jmp   HALT
        .assert * <= HALT, lderror, "bench driver grows into its halt page"

; ---------------------------------------------------------------------
; kind 0 -- the shipped fill (listing 00/723D..00/7264 + 00/2BE1..00/2D45)
zero_pg_base_entry:
        lda   #BC_KIND_BANK
        sta   K_BC_DSTKIND
        lda   PRC_CHLD_BANK
        sta   K_BC_DSTBANK
        clc
        lda   PRC_LOADADR
        adc   PRC_IMAGE_LEN
        sta   K_BC_DSTADDR
        lda   PRC_LOADADR+1
        adc   PRC_IMAGE_LEN+1
        sta   K_BC_DSTADDR+1
        stz   K_BC_LEN
        stz   K_BC_LEN+1
        jsr   bankcopyz_base_entry
        rts
zero_pg_base_entry_end:

bankcopyz_base_entry:
        lda   #1                        ; BankCopyZ (00/2BE1)
        sta   K_BC_ZPAGE
        lda   RD80STORE                 ; BC_ENTRY (00/2BEB)
        and   #$80
        sta   K_BC_SAVE80
        lda   RDPAGE2
        and   #$80
        sta   K_BC_SAVEP2
        lda   RDHIRES
        and   #$80
        sta   K_BC_SAVEHI
        sta   CLR80STORE
        stz   K_BC_ERR
        lda   K_BC_LEN
        ora   K_BC_LEN+1
        beq   base_zpage
        jmp   HALT                      ; trap: the bench never copies
base_zpage:
        lda   K_BC_ZPAGE                ; BC_ZPAGE (00/2CEE)
        beq   base_restore
        lda   K_BC_DSTADDR+1
        cmp   #$BE
        bcc   base_fillok
        lda   #1
        sta   K_BC_ERR
        bra   base_restore
base_fillok:
        lda   K_BC_DSTADDR
        sta   K_CPY_PROC
        lda   K_BC_DSTADDR+1
        sta   K_CPY_PROC+1
        php
        sei
        lda   K_BC_DSTBANK
        sta   BANKSEL
        sta   RAMWRTAUX
        lda   #0
        ldy   #0
baseline_body_start:
        sta   (K_CPY_PROC),y
        iny
        sta   (K_CPY_PROC),y
        iny
        sta   (K_CPY_PROC),y
        iny
        sta   (K_CPY_PROC),y
        iny
        sta   (K_CPY_PROC),y
        iny
        sta   (K_CPY_PROC),y
        iny
        sta   (K_CPY_PROC),y
        iny
        sta   (K_CPY_PROC),y
        iny
        bne   baseline_body_start
baseline_body_end:
        sta   RAMWRTMAIN
        plp
base_restore:                           ; BC_RESTORE (00/2D38)
        lda   K_BC_SAVE80
        beq   base_off
        sta   SET80STORE
        bra   base_done
base_off:
        sta   CLR80STORE
base_done:
        rts
bankcopyz_base_entry_end:

; ---------------------------------------------------------------------
; kind 1 -- four stride-64 patched bases
zero_pg_c64_entry:
        lda   #BC_KIND_BANK
        sta   K_BC_DSTKIND
        lda   PRC_CHLD_BANK
        sta   K_BC_DSTBANK
        clc
        lda   PRC_LOADADR
        adc   PRC_IMAGE_LEN
        sta   K_BC_DSTADDR
        lda   PRC_LOADADR+1
        adc   PRC_IMAGE_LEN+1
        sta   K_BC_DSTADDR+1
        stz   K_BC_LEN
        stz   K_BC_LEN+1
        jsr   bankcopyz_c64_entry
        rts
zero_pg_c64_entry_end:

bankcopyz_c64_entry:
        lda   #1
        sta   K_BC_ZPAGE
        lda   RD80STORE
        and   #$80
        sta   K_BC_SAVE80
        lda   RDPAGE2
        and   #$80
        sta   K_BC_SAVEP2
        lda   RDHIRES
        and   #$80
        sta   K_BC_SAVEHI
        sta   CLR80STORE
        stz   K_BC_ERR
        lda   K_BC_LEN
        ora   K_BC_LEN+1
        beq   c64_zpage
        jmp   HALT
c64_zpage:
        lda   K_BC_ZPAGE
        beq   c64_restore
        lda   K_BC_DSTADDR+1
        cmp   #$BE
        bcc   c64_fillok
        lda   #1
        sta   K_BC_ERR
        bra   c64_restore
c64_fillok:
        lda   K_BC_DSTADDR
        sta   K_CPY_PROC
        lda   K_BC_DSTADDR+1
        sta   K_CPY_PROC+1
        php
        sei
        lda   K_BC_DSTADDR             ; -- the four bases, RAMWRT main
        sta   c64_0+1
        lda   K_BC_DSTADDR+1
        sta   c64_0+2
        clc
        lda   K_BC_DSTADDR
        adc   #64
        sta   c64_1+1
        lda   K_BC_DSTADDR+1
        adc   #0
        sta   c64_1+2
        clc
        lda   K_BC_DSTADDR
        adc   #128
        sta   c64_2+1
        lda   K_BC_DSTADDR+1
        adc   #0
        sta   c64_2+2
        clc
        lda   K_BC_DSTADDR
        adc   #192
        sta   c64_3+1
        lda   K_BC_DSTADDR+1
        adc   #0
        sta   c64_3+2
        lda   K_BC_DSTBANK
        sta   BANKSEL
        sta   RAMWRTAUX
        ldx   #0
c64_body_start:
c64_0:
        stz   a:$0100,x
c64_1:
        stz   a:$0100,x
c64_2:
        stz   a:$0100,x
c64_3:
        stz   a:$0100,x
        inx
        cpx   #64
        bne   c64_body_start
c64_body_end:
        sta   RAMWRTMAIN
        plp
c64_restore:
        lda   K_BC_SAVE80
        beq   c64_off
        sta   SET80STORE
        bra   c64_done
c64_off:
        sta   CLR80STORE
c64_done:
        rts
bankcopyz_c64_entry_end:

; ---------------------------------------------------------------------
; kind 2 -- eight stride-32 patched bases
zero_pg_c32_entry:
        lda   #BC_KIND_BANK
        sta   K_BC_DSTKIND
        lda   PRC_CHLD_BANK
        sta   K_BC_DSTBANK
        clc
        lda   PRC_LOADADR
        adc   PRC_IMAGE_LEN
        sta   K_BC_DSTADDR
        lda   PRC_LOADADR+1
        adc   PRC_IMAGE_LEN+1
        sta   K_BC_DSTADDR+1
        stz   K_BC_LEN
        stz   K_BC_LEN+1
        jsr   bankcopyz_c32_entry
        rts
zero_pg_c32_entry_end:

.macro PATCH32 slot, off
        clc
        lda   K_BC_DSTADDR
        adc   #off
        sta   slot+1
        lda   K_BC_DSTADDR+1
        adc   #0
        sta   slot+2
.endmacro

bankcopyz_c32_entry:
        lda   #1
        sta   K_BC_ZPAGE
        lda   RD80STORE
        and   #$80
        sta   K_BC_SAVE80
        lda   RDPAGE2
        and   #$80
        sta   K_BC_SAVEP2
        lda   RDHIRES
        and   #$80
        sta   K_BC_SAVEHI
        sta   CLR80STORE
        stz   K_BC_ERR
        lda   K_BC_LEN
        ora   K_BC_LEN+1
        beq   c32_zpage
        jmp   HALT
c32_zpage:
        lda   K_BC_ZPAGE
        bne   c32_zfill
        jmp   c32_restore
c32_zfill:
        lda   K_BC_DSTADDR+1
        cmp   #$BE
        bcc   c32_fillok
        lda   #1
        sta   K_BC_ERR
        jmp   c32_restore
c32_fillok:
        lda   K_BC_DSTADDR
        sta   K_CPY_PROC
        lda   K_BC_DSTADDR+1
        sta   K_CPY_PROC+1
        php
        sei
        lda   K_BC_DSTADDR             ; -- the eight bases, RAMWRT main
        sta   c32_0+1
        lda   K_BC_DSTADDR+1
        sta   c32_0+2
        PATCH32 c32_1, 32
        PATCH32 c32_2, 64
        PATCH32 c32_3, 96
        PATCH32 c32_4, 128
        PATCH32 c32_5, 160
        PATCH32 c32_6, 192
        PATCH32 c32_7, 224
        lda   K_BC_DSTBANK
        sta   BANKSEL
        sta   RAMWRTAUX
        ldx   #0
c32_body_start:
c32_0:
        stz   a:$0100,x
c32_1:
        stz   a:$0100,x
c32_2:
        stz   a:$0100,x
c32_3:
        stz   a:$0100,x
c32_4:
        stz   a:$0100,x
c32_5:
        stz   a:$0100,x
c32_6:
        stz   a:$0100,x
c32_7:
        stz   a:$0100,x
        inx
        cpx   #32
        bne   c32_body_start
c32_body_end:
        sta   RAMWRTMAIN
        plp
c32_restore:
        lda   K_BC_SAVE80
        beq   c32_off
        sta   SET80STORE
        bra   c32_done
c32_off:
        sta   CLR80STORE
c32_done:
        rts
bankcopyz_c32_entry_end:

; ---------------------------------------------------------------------
; kind 3 -- sixteen stride-16 patched bases
zero_pg_c16_entry:
        lda   #BC_KIND_BANK
        sta   K_BC_DSTKIND
        lda   PRC_CHLD_BANK
        sta   K_BC_DSTBANK
        clc
        lda   PRC_LOADADR
        adc   PRC_IMAGE_LEN
        sta   K_BC_DSTADDR
        lda   PRC_LOADADR+1
        adc   PRC_IMAGE_LEN+1
        sta   K_BC_DSTADDR+1
        stz   K_BC_LEN
        stz   K_BC_LEN+1
        jsr   bankcopyz_c16_entry
        rts
zero_pg_c16_entry_end:

.macro PATCH16 slot, off
        clc
        lda   K_BC_DSTADDR
        adc   #off
        sta   slot+1
        lda   K_BC_DSTADDR+1
        adc   #0
        sta   slot+2
.endmacro

bankcopyz_c16_entry:
        lda   #1
        sta   K_BC_ZPAGE
        lda   RD80STORE
        and   #$80
        sta   K_BC_SAVE80
        lda   RDPAGE2
        and   #$80
        sta   K_BC_SAVEP2
        lda   RDHIRES
        and   #$80
        sta   K_BC_SAVEHI
        sta   CLR80STORE
        stz   K_BC_ERR
        lda   K_BC_LEN
        ora   K_BC_LEN+1
        beq   c16_zpage
        jmp   HALT
c16_zpage:
        lda   K_BC_ZPAGE
        bne   c16_zfill
        jmp   c16_restore
c16_zfill:
        lda   K_BC_DSTADDR+1
        cmp   #$BE
        bcc   c16_fillok
        lda   #1
        sta   K_BC_ERR
        jmp   c16_restore
c16_fillok:
        lda   K_BC_DSTADDR
        sta   K_CPY_PROC
        lda   K_BC_DSTADDR+1
        sta   K_CPY_PROC+1
        php
        sei
        lda   K_BC_DSTADDR             ; -- the sixteen bases, RAMWRT main
        sta   c16_0+1
        lda   K_BC_DSTADDR+1
        sta   c16_0+2
        PATCH16 c16_1, 16
        PATCH16 c16_2, 32
        PATCH16 c16_3, 48
        PATCH16 c16_4, 64
        PATCH16 c16_5, 80
        PATCH16 c16_6, 96
        PATCH16 c16_7, 112
        PATCH16 c16_8, 128
        PATCH16 c16_9, 144
        PATCH16 c16_10, 160
        PATCH16 c16_11, 176
        PATCH16 c16_12, 192
        PATCH16 c16_13, 208
        PATCH16 c16_14, 224
        PATCH16 c16_15, 240
        lda   K_BC_DSTBANK
        sta   BANKSEL
        sta   RAMWRTAUX
        ldx   #0
c16_body_start:
c16_0:
        stz   a:$0100,x
c16_1:
        stz   a:$0100,x
c16_2:
        stz   a:$0100,x
c16_3:
        stz   a:$0100,x
c16_4:
        stz   a:$0100,x
c16_5:
        stz   a:$0100,x
c16_6:
        stz   a:$0100,x
c16_7:
        stz   a:$0100,x
c16_8:
        stz   a:$0100,x
c16_9:
        stz   a:$0100,x
c16_10:
        stz   a:$0100,x
c16_11:
        stz   a:$0100,x
c16_12:
        stz   a:$0100,x
c16_13:
        stz   a:$0100,x
c16_14:
        stz   a:$0100,x
c16_15:
        stz   a:$0100,x
        inx
        cpx   #16
        bne   c16_body_start
c16_body_end:
        sta   RAMWRTMAIN
        plp
c16_restore:
        lda   K_BC_SAVE80
        beq   c16_off
        sta   SET80STORE
        bra   c16_done
c16_off:
        sta   CLR80STORE
c16_done:
        rts
bankcopyz_c16_entry_end:
