; bulkio_bench.s -- A2-1057: deterministic a2emu65 microbenchmark for the
; A2-1003 bulk copy engine (os/maux/direct/bulkio.s) and its pre-flip
; callers. One copy operation per run; the host preloads both buffers and
; reads them back with --dump. The ABI cells and entry addresses are the
; production ones, so the same driver measures the baseline page and an
; optimized page.
;
; Parameters (host --load main:0x0010:params.bin, 3 bytes):
;   $10  length low byte
;   $11  length high byte (full 256-byte pages; file calls only)
;   $12  kind: 0 vfs read-aux (bank 59 -> main), 1 vfs write-aux
;         (main -> bank 59), 2 file write (bank 59 -> main, X=0),
;         3 file read (main -> bank 59, X=2)
; The host verifies the copied bytes; $14 records the call returned.

BENCH_LEN   = $10
BENCH_HIGH  = $11
BENCH_KIND  = $12
BENCH_MARK  = $14

        .include "kbind.inc"    ; K_PRC_USER_PTR, K_CURBANK move with the kernel

K_CPY_PROC     = $F7
K_CPY_MAIN     = $F9
K_CPY_LEN      = $FB
BULK_ZP        = $52    ; live bulk bank
TMPFS_ZP       = $53    ; tmpfs bank, $FF when disabled
RWBANK         = $C073

BULK_VFS   = $E103
BULK_FILE  = $E106
RAMRDMAIN  = $C002
LCBANK1RAM = $C083

AUXSRC     = $4000
MAINDST    = $B800
HALT       = $0500

        .segment "CODE"
start:
        sei
        ldx #$FF
        txs
        stz BENCH_MARK
        lda #59                 ; the process bank: aux59 holds AUXSRC
        sta BULK_ZP
        sta K_CURBANK
        sta RWBANK
        lda #$FF
        sta TMPFS_ZP
        bit LCBANK1RAM          ; LC RAM read + write-enable, bank 2
        bit LCBANK1RAM
        lda BENCH_KIND
        cmp #2
        bcc @vfs
; file calls: K_PRC_USER_PTR is the caller's bank buffer, K_CPY_MAIN is
; K_PMLI_XFER_BUF ($B800); X selects the direction (0 = bank->main,
; 2 = main->bank), A:Y the 16-bit count.
        lda #<AUXSRC
        sta K_PRC_USER_PTR
        lda #>AUXSRC
        sta K_PRC_USER_PTR+1
        ldx #0
        lda BENCH_KIND
        cmp #2
        beq @filego
        ldx #2
@filego: lda BENCH_HIGH
        ldy BENCH_LEN
        jsr BULK_FILE
        bra @done
; vfs calls: the VFS layer leaves the two pointers and the low length
; byte in the A2-1003 cells, the high byte in A; X = 0 reads the bank,
; X = 2 writes it.
@vfs:   lda #<AUXSRC
        sta K_CPY_PROC
        lda #>AUXSRC
        sta K_CPY_PROC+1
        lda #<MAINDST
        sta K_CPY_MAIN
        lda #>MAINDST
        sta K_CPY_MAIN+1
        lda BENCH_LEN
        sta K_CPY_LEN
        ldx #0
        lda BENCH_KIND
        beq @vfsgo
        ldx #2
@vfsgo:  lda BENCH_HIGH        ; A = high count byte (16-bit VFS ABI)
        jsr BULK_VFS
@done:  lda #$A5
        sta BENCH_MARK
        jmp HALT
        .assert * <= HALT, lderror, "bench driver grows into its halt page"
