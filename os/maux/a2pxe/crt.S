; crt.S -- A2-935: entry of the A2PXE loader (stage 2 of a2boot's chain: stage 1 reads it from
; the sectors the image builder recorded, checks "A2S2" and jumps to $0C04 with X = slot * 16).
; No firmware, no ProDOS: the loader needs a 6502 that has the //e's soft switches.

        .zeropage __rc0, __rc1

        .section .header,"ax",@progbits
        .byte   'A', '2', 'S', '2'      ; stage 1 checks this
        .globl  _start
_start:
        sei
        cld
        stx     boot_x                  ; slot * 16; zero page, so the bss clear below keeps it
        ldx     #$FF
        txs
        lda     #<__stack
        sta     __rc0
        lda     #>__stack
        sta     __rc1
        ; zero .bss (the C globals are not in the loaded file)
        lda     #<__bss_start
        sta     zp_a
        lda     #>__bss_start
        sta     zp_a+1
        ldy     #0
bss_loop:
        lda     zp_a
        cmp     #<__bss_end
        lda     zp_a+1
        sbc     #>__bss_end
        bcs     bss_done
        tya
        sta     (zp_a),y
        inc     zp_a
        bne     bss_loop
        inc     zp_a+1
        bne     bss_loop
bss_done:
        jsr     main
halt:   jmp     halt

; Hand over: the stack as the firmware gave it, X = the boot slot, then the payload's entry
; (px_entry, set by main). Never returns.
        .section .text.exec_payload,"ax",@progbits
        .globl  exec_payload
exec_payload:
        sei
        cld
        ldx     #$FF
        txs
        ldx     boot_x
        jmp     (px_entry)

        .section .zp.bss,"aw",@nobits
        .globl  boot_x, rx_dst, rx_cnt, rx_crc, rx_dr, c32, c32_ptr, c32_cnt
boot_x: .zero   1
zp_a:   .zero   2
rx_dst: .zero   2               ; rx_pull_crc: where the bytes go
rx_cnt: .zero   2               ;   how many
rx_crc: .zero   2               ;   the running CRC-16 (lo, hi)
rx_dr:  .zero   2               ;   the W5100's data port ($C0n7)
c32:    .zero   4               ; crc32_run: the running CRC-32, lowest byte first
c32_ptr:.zero   2               ;   what to run it over
c32_cnt:.zero   2               ;   how many bytes

; ---- tables ----------------------------------------------------------------------------------
; crc_init: build crc16_hi/crc16_lo (CRC-16/CCITT-FALSE, poly $1021, a byte a table) and
; crc32_tab (CRC-32/IEEE, reflected poly $EDB88320, byte k of entry i at crc32_tab + 256 * k + i):
; the values px_crc16_entry and px_crc32_entry give in a2pxe.h, which the host test checks.
; Uses c32 and rx_crc as scratch. Destroys A, X, Y.
        .section .text.crc_init,"ax",@progbits
        .globl  crc_init
crc_init:
        ldx     #0
t16:    stx     rx_crc+1        ; entry i: i in the high byte
        lda     #0
        sta     rx_crc
        ldy     #8
t16b:   asl     rx_crc
        rol     rx_crc+1
        bcc     t16n
        lda     rx_crc+1
        eor     #$10
        sta     rx_crc+1
        lda     rx_crc
        eor     #$21
        sta     rx_crc
t16n:   dey
        bne     t16b
        lda     rx_crc+1
        sta     crc16_hi,x
        lda     rx_crc
        sta     crc16_lo,x
        inx
        bne     t16
        ; the CRC-32 table: entry i starts as i in the lowest byte, 8 shifts right
t32:    stx     c32
        lda     #0
        sta     c32+1
        sta     c32+2
        sta     c32+3
        ldy     #8
t32b:   lsr     c32+3
        ror     c32+2
        ror     c32+1
        ror     c32
        bcc     t32n
        lda     c32+3
        eor     #$ED
        sta     c32+3
        lda     c32+2
        eor     #$B8
        sta     c32+2
        lda     c32+1
        eor     #$83
        sta     c32+1
        lda     c32
        eor     #$20
        sta     c32
t32n:   dey
        bne     t32b
        lda     c32
        sta     crc32_tab,x
        lda     c32+1
        sta     crc32_tab+$100,x
        lda     c32+2
        sta     crc32_tab+$200,x
        lda     c32+3
        sta     crc32_tab+$300,x
        inx
        bne     t32
        rts

; ---- the hot loops ---------------------------------------------------------------------------
; rx_pull_crc: rx_cnt bytes from the W5100's data port (rx_dr: its address autoincrements in
; the chip) to (rx_dst), through the CRC-16 in rx_crc: 37 cycles a byte. crc16_hi/crc16_lo are
; the 256-byte tables of main.c. The port's address is patched into the two loads (the loader
; is in RAM). Destroys A, X, Y.
        .section .text.rx_pull_crc,"ax",@progbits
        .globl  rx_pull_crc
rx_pull_crc:
        lda     rx_dr
        sta     rd1+1
        sta     rd2+1
        lda     rx_dr+1
        sta     rd1+2
        sta     rd2+2
        ldy     #0
        lda     rx_cnt+1
        beq     tail
page:
rd1:    lda     $C0B7           ; (patched)
        sta     (rx_dst),y
        eor     rx_crc+1
        tax
        lda     rx_crc
        eor     crc16_hi,x
        sta     rx_crc+1
        lda     crc16_lo,x
        sta     rx_crc
        iny
        bne     page
        inc     rx_dst+1
        dec     rx_cnt+1
        bne     page
tail:   lda     rx_cnt
        beq     pull_done
rest:
rd2:    lda     $C0B7           ; (patched)
        sta     (rx_dst),y
        eor     rx_crc+1
        tax
        lda     rx_crc
        eor     crc16_hi,x
        sta     rx_crc+1
        lda     crc16_lo,x
        sta     rx_crc
        iny
        cpy     rx_cnt
        bne     rest
pull_done:
        rts

; crc32_run: c32 = the CRC-32 state after c32_cnt more bytes from (c32_ptr), with the four
; byte-sliced tables at crc32_tab ($0800): 52 cycles a byte. Destroys A, X, Y.
        .section .text.crc32_run,"ax",@progbits
        .globl  crc32_run
crc32_run:
        ldy     #0
        lda     c32_cnt+1
        beq     c_tail
c_page:
        lda     (c32_ptr),y
        eor     c32
        tax
        lda     c32+1
        eor     crc32_tab,x
        sta     c32
        lda     c32+2
        eor     crc32_tab+$100,x
        sta     c32+1
        lda     c32+3
        eor     crc32_tab+$200,x
        sta     c32+2
        lda     crc32_tab+$300,x
        sta     c32+3
        iny
        bne     c_page
        inc     c32_ptr+1
        dec     c32_cnt+1
        bne     c_page
c_tail: lda     c32_cnt
        beq     c_done
c_rest:
        lda     (c32_ptr),y
        eor     c32
        tax
        lda     c32+1
        eor     crc32_tab,x
        sta     c32
        lda     c32+2
        eor     crc32_tab+$100,x
        sta     c32+1
        lda     c32+3
        eor     crc32_tab+$200,x
        sta     c32+2
        lda     crc32_tab+$300,x
        sta     c32+3
        iny
        cpy     c32_cnt
        bne     c_rest
c_done: rts

; The way out: back to a 40-column text screen as the firmware leaves it, then the Monitor
; (what CALL -151 enters) or Applesoft's cold start. The ROM is what is mapped above $D000.
        .section .text.fallback,"ax",@progbits
        .globl  fall_monitor
fall_monitor:
        ldx     #$FF
        txs
        jsr     rom_text
        jmp     $FF69

        .globl  fall_basic
fall_basic:
        ldx     #$FF
        txs
        jsr     rom_text
        jmp     $E000

rom_text:
        cld
        sta     $C00C           ; 40 columns
        sta     $C000           ; 80STORE off
        sta     $C00E           ; the main character set
        bit     $C051           ; text
        bit     $C054           ; page 1
        sta     $C002           ; RAMRD, RAMWRT and ALTZP main
        sta     $C004
        sta     $C008
        bit     $C082           ; the ROM above $D000
        jsr     $FB2F           ; INIT: text window, mode
        jmp     $FC58           ; HOME, and back to our caller

; The configuration (px_cfg in a2pxe.h) with the bench network as its defaults;
; scripts/a2pxe_image.py finds PXCF and writes its options over it. 64 bytes.
        .section .rodata.cfg,"a",@progbits
        .globl  cfg
cfg:
        .ascii  "PXCF"
        .byte   3                       ; the Uthernet II is in slot 3
        .byte   10, 42, 0, 2            ; this machine
        .byte   255, 255, 255, 0        ; mask
        .byte   10, 42, 0, 1            ; gateway
        .byte   10, 42, 0, 1            ; server
        .byte   $02, $A2, $2E, $19, $83, $01    ; MAC
        .word   6502                    ; server port
        .word   6503                    ; our port
        .zero   33                      ; payload name: the server's default
