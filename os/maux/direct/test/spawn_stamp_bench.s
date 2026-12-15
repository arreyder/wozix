; spawn_stamp_bench.s -- A2-1186: matched a2emu65 microbenchmark for
; PRC_STMP_BANK's 256-byte FFP_SYSC_ENT -> $FF00 page copy
; (third_party/src/maux-patched/src/kernel/procspawn3.s). One call per run.
; The host preloads the template page with a pattern; after the call the
; driver re-reads the copied page through the child bank's LC $FF00 window
; and leaves a 16-bit byte-sum at $16/$17, which the host compares with the
; host-side expectation. The prologue/epilogue and the loop operands are the
; production ones, so the same driver measures the shipped byte loop and the
; candidate 16x literal unroll; scripts/bench-spawn-stamp.py also
; byte-compares both bodies against the built kernel listing and sums the
; profile cycles per routine (entry..rts).
;
; Parameters (host --load main:0x0010:params.bin, 1 byte):
;   $10  kind: 0 = baseline loop, 1 = 16x unrolled loop
;   $14  records the call returned (host checks it)
;   $0400/$0401 16-bit sum of (byte XOR index) over the copied page (host checks it)

BENCH_KIND = $10
BENCH_MARK = $14
BENCH_SUM  = $0400              ; main RAM: the sum is written while ALTZP is aux
BENCH_TMP  = $0402              ; main RAM: holds Y for the position-mixed sum

FFP_SYSC_ENT = $2348            ; the built template address (listing)
P_BANK       = $DB              ; process.s
BANKSEL      = $C073
LCBANK2_RAM  = $C08B            ; the production prologue reads this twice
ALTZPAUX     = $C009
ALTZPMAIN    = $C008
BANK_ID      = $FF2E
HALT         = $0500

        .segment "CODE"

start:
        sei
        ldx   #$FF
        txs
        stz   BENCH_MARK
        stz   BENCH_SUM
        stz   BENCH_SUM+1
        lda   #59                   ; the bank number the routine stamps
        ldx   BENCH_KIND
        beq   @baseline
        jsr   candidate_entry
        bra   @sum
@baseline:
        jsr   baseline_entry
@sum:
        ; the routine left bank 59 selected, LC RAM read/write enabled and
        ; ALTZP main; re-select ALTZP aux to see the child's $FF00 page.
        sta   ALTZPAUX
        ldy   #0
@sumloop:
        lda   $FF00,y
        sty   BENCH_TMP             ; the sum mixes the index in, so a
        eor   BENCH_TMP             ; swapped pair cannot pass the oracle
        clc
        adc   BENCH_SUM
        sta   BENCH_SUM
        bcc   :+
        inc   BENCH_SUM+1
:       iny
        bne   @sumloop
        sta   ALTZPMAIN
        lda   #$A5
        sta   BENCH_MARK
        jmp   HALT
        .assert * <= HALT, lderror, "bench driver grows into its halt page"

; ---------------------------------------------------------- baseline
; PRC_STMP_BANK as built at 243c550 (listing 00/74F0..00/750B).
baseline_entry:
        sta   P_BANK
        tax
        sta   BANKSEL
        lda   LCBANK2_RAM
        lda   LCBANK2_RAM
        sta   ALTZPAUX
        ldy   #0
baseline_body_start:
        lda   FFP_SYSC_ENT+0,y
        sta   $FF00+0,y
        iny
        bne   baseline_body_start
baseline_body_end:
        txa
        sta   BANK_ID
        sta   ALTZPMAIN
        rts
baseline_entry_end:

; --------------------------------------------------------- candidate
; The 16x literal unroll the A2-1186 patch installs (no self-modification;
; the base operands are assembly-time constants).
candidate_entry:
        sta   P_BANK
        tax
        sta   BANKSEL
        lda   LCBANK2_RAM
        lda   LCBANK2_RAM
        sta   ALTZPAUX
        ldy   #0
candidate_body_start:
        lda   FFP_SYSC_ENT+0,y
        sta   $FF00+0,y
        lda   FFP_SYSC_ENT+1,y
        sta   $FF00+1,y
        lda   FFP_SYSC_ENT+2,y
        sta   $FF00+2,y
        lda   FFP_SYSC_ENT+3,y
        sta   $FF00+3,y
        lda   FFP_SYSC_ENT+4,y
        sta   $FF00+4,y
        lda   FFP_SYSC_ENT+5,y
        sta   $FF00+5,y
        lda   FFP_SYSC_ENT+6,y
        sta   $FF00+6,y
        lda   FFP_SYSC_ENT+7,y
        sta   $FF00+7,y
        lda   FFP_SYSC_ENT+8,y
        sta   $FF00+8,y
        lda   FFP_SYSC_ENT+9,y
        sta   $FF00+9,y
        lda   FFP_SYSC_ENT+10,y
        sta   $FF00+10,y
        lda   FFP_SYSC_ENT+11,y
        sta   $FF00+11,y
        lda   FFP_SYSC_ENT+12,y
        sta   $FF00+12,y
        lda   FFP_SYSC_ENT+13,y
        sta   $FF00+13,y
        lda   FFP_SYSC_ENT+14,y
        sta   $FF00+14,y
        lda   FFP_SYSC_ENT+15,y
        sta   $FF00+15,y
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        iny
        bne   candidate_body_start
candidate_body_end:
        txa
        sta   BANK_ID
        sta   ALTZPMAIN
        rts
candidate_entry_end:
