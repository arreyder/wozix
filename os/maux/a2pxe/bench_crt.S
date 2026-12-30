; bench_crt.S -- A2-944: a2bench's resident part, the assembly: the entry (and the reset entry), the
; routines that must not be C (running a program and getting back, the COUT hook, aux memory from
; page 1, the receive loop, booting a slot) and the way out. Linked at BN_BASE; the stub that a2pxe
; enters ($4000) copied it there.

#include "a2bench.h"

        .zeropage __rc0, __rc1

        .section .header,"ax",@progbits
        .globl  bench_start
bench_start:                            ; BN_BASE + 0
        jmp     bench_init
        .globl  bench_reset
bench_reset:                            ; BN_BASE + 3: what the reset vector ($03F2) points at
        jmp     reset_entry

bench_init:
        sei
        cld
        stx     boot_x                  ; slot * 16, as a2pxe gave it
        ldx     #$FF
        txs
        lda     #<__stack
        sta     __rc0
        lda     #>__stack
        sta     __rc1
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

; a reset (Ctrl-Reset, or the reset line): the stack and the soft stack afresh, the soft switches as
; the reset leaves them, and back to the loop. Nothing is cleared: the resident part is as it was.
reset_entry:
        sei
        cld
        ldx     #$FF
        txs
        lda     #<__reset_stack
        sta     __rc0
        lda     #>__reset_stack
        sta     __rc1
        jsr     reset_main
        jmp     halt

; ---- running a program --------------------------------------------------------------------------------
; run_guarded: the program at (run_addr), A, X, Y from run_in; returns with the registers it left in
; run_out (A, X, Y, P). The zero page $60-$9F, the stack pointer, CSW ($36/$37) and the soft switches
; are put back. Output through COUT ($FDED -> JMP (CSW)) is captured by cout_hook.
        .section .text.run,"ax",@progbits
        .globl  run_guarded
run_guarded:
        sei
        cld
        ldx     #$3F
rg1:    lda     $60,x
        sta     zp_copy,x
        dex
        bpl     rg1
        tsx
        stx     run_sp
        lda     $36
        sta     csw_save
        lda     $37
        sta     csw_save+1
        lda     #1
        sta     run_active
        lda     #<cout_hook
        sta     $36
        lda     #>cout_hook
        sta     $37
        lda     run_in
        ldx     run_in+1
        ldy     run_in+2
        jsr     call_prog
        php
        sta     run_out
        stx     run_out+1
        sty     run_out+2
        pla
        sta     run_out+3
        ldx     run_sp
        txs
        sei
        cld
        sta     $C002                   ; main RAM, main zero page and stack, ROM
        sta     $C004
        sta     $C008
        bit     $C082
        lda     csw_save
        sta     $36
        lda     csw_save+1
        sta     $37
        lda     #0
        sta     run_active
        ldx     #$3F
rg2:    lda     zp_copy,x
        sta     $60,x
        dex
        bpl     rg2
        rts
call_prog:
        jmp     (run_addr)

; the output vector's routine: keep the character (registers as they were), count what does not fit
        .globl  cout_hook
cout_hook:
        php
        sta     oc_a
        txa
        pha
        lda     out_len+1
        cmp     #BN_OUT_MAX >> 8
        bcs     oc_lost
        lsr     a
        ldx     out_len
        lda     oc_a
        bcs     oc_hi
        sta     out_buf,x
        bcc     oc_inc
oc_hi:  sta     out_buf+256,x
oc_inc: inc     out_len
        bne     oc_done
        inc     out_len+1
        jmp     oc_done
oc_lost:
        inc     out_lost
        bne     oc_done
        inc     out_lost+1
oc_done:
        pla
        tax
        lda     oc_a
        plp
        rts

; ---- auxiliary memory from page 1 ------------------------------------------------------------------------
; RAMRD and RAMWRT take instruction fetches too, so the code that sets them runs from the stack page
; ($0100, ALTZP, not RAMRD), where C copies p1_image before each use. In: ($9A) the aux address,
; ($9C) the main buffer, $9E the count (at most 255). 80STORE is off while it works (it would put the
; text page's reads and writes on PAGE2), and back on after.
        .section .rodata.p1,"a",@progbits
        .globl  p1_image, p1_image_end, p1_write_off
p1_image:
p1_read:
        sta     $C000
        sta     $C003                   ; RAMRD on
        ldy     #0
rl:     cpy     $9E
        beq     rd
        lda     ($9A),y
        sta     ($9C),y
        iny
        bne     rl
rd:     sta     $C002
        sta     $C001
        rts
p1_write:
        sta     $C000
        sta     $C005                   ; RAMWRT on
        ldy     #0
wl:     cpy     $9E
        beq     wd
        lda     ($9C),y
        sta     ($9A),y
        iny
        bne     wl
wd:     sta     $C004
        sta     $C001
        rts
p1_image_end:
p1_write_off = p1_write - p1_image

; ---- the receive loop (as a2nbd's: CRC-16 over what the W5100 gives) ----------------------------------------
        .section .text.crc_init,"ax",@progbits
        .globl  crc_init
crc_init:
        ldx     #0
t16:    stx     rx_crc+1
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
        rts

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
rd1:    lda     $C0B7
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
rd2:    lda     $C0B7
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

; ---- the way out and the way on ------------------------------------------------------------------------------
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
        sta     $C00C
        sta     $C000
        sta     $C00E
        bit     $C051
        bit     $C054
        sta     $C002
        sta     $C004
        sta     $C008
        bit     $C082
        jsr     $FB2F
        jmp     $FC58

; boot the card in slot go_n: the screen as the firmware leaves it, the slot ROMs mapped, its boot
; ROM at $Cn00 entered with X = slot * 16 (and in $2B and $43, where boot code looks)
        .globl  go_slot
go_slot:
        sei
        cld
        ldx     #$FF
        txs
        jsr     rom_text
        sta     $C006                   ; SLOTCXROM: the cards' ROMs, not the internal ones
        lda     go_n
        ora     #$C0
        sta     gj+2
        lda     #0
        sta     gj+1
        lda     go_n
        asl     a
        asl     a
        asl     a
        asl     a
        sta     $2B
        sta     $43
        tax
gj:     jmp     $C500                   ; (patched)

; enter a payload as a2pxe does: X = the boot slot * 16
        .globl  go_payload
go_payload:
        sei
        cld
        ldx     #$FF
        txs
        ldx     boot_x
        jmp     (go_vec)

; boot the block a2bench read to $0800: slot 5 * 16 in X, $2B and $43, and $0801, as the //e's
; firmware enters a boot block (the card's ROMs are mapped, the screen and the ROM as rom_text leaves
; them). $03E0-$03E2 get the A2-1294 handoff ($42 $59 and the unit the block came from) before the
; jump; go_boot is only reached when the SmartPort read succeeded, so a failed read stages nothing.
; Nothing here comes back.
        .globl  go_boot
go_boot:
        sei
        cld
        ldx     #$FF
        txs
        jsr     rom_text
        sta     $C006                   ; SLOTCXROM: the cards' ROMs, not the internal ones
        lda     #$42                    ; A2-1294 handoff: stage 1 reads $03E0-$03E2
        sta     $03E0
        lda     #$59
        sta     $03E1
        lda     sp_list+1               ; the unit sp_boot_unit read the block from
        sta     $03E2
        ldx     #$50                    ; slot 5 * 16
        stx     $2B
        stx     $43
        jmp     $0801

; A2-1301: one SmartPort call. sp_cmd (C, 0 STATUS or 1 READ_BLOCK) and sp_list (C: 3, unit, buffer
; lo hi, block 23 bits) are read; sp_err (C) is 0 when it worked, $FF when slot 5 has no SmartPort
; firmware, else the card's own error. The entry is the byte at $C5FF plus 3, called with the command
; and the parameter list behind the JSR (a2flash's discovery). A card trashes zero page well beyond
; the $40-$4F the protocol names (the lab's writes $20-$4F and $60-$9F), which is where LLVM-MOS keeps
; the C registers ($60-$7F) and its zero page ($80-$9F): those are saved and put back, so the C
; caller goes on. Called from C as void sp_call(void), so nothing depends on the C argument convention.
        .globl  sp_call
sp_call:
        lda     sp_cmd
        sta     sp_inline
        ldx     #0
sp_save:
        lda     $60,x                   ; $60-$9F: the C registers and its zero page
        sta     scratch,x               ; into scratch[0..63] (C's, and free while we are here)
        inx
        cpx     #$40
        bne     sp_save
        lda     $C501                   ; a SmartPort: $Cn01=$20 (and $Cn05=$03: a2flash's check)
        cmp     #$20
        bne     sp_none
        lda     $C505
        cmp     #$03
        bne     sp_none
        lda     $C5FF                   ; the SmartPort entry is the ProDOS entry + 3
        clc
        adc     #3
        sta     sp_j+1
        lda     #$C5
        sta     sp_j+2
sp_j:   jsr     $C50D                   ; (patched)
sp_inline:
        .byte   0                       ; the command (patched from sp_cmd)
        .word   sp_list                 ; the parameter list
        bcc     sp_done                 ; carry clear: it worked, A = 0
        sta     sp_err                  ; else A = the card's error code
        jmp     sp_back
sp_none:
        lda     #$FF
sp_done:
        sta     sp_err
sp_back:
        ldx     #0
sp_up:
        lda     scratch,x
        sta     $60,x
        inx
        cpx     #$40
        bne     sp_up
        lda     sp_err
        rts

; ---- variables ---------------------------------------------------------------------------------------------------
        .section .bss,"aw",@nobits
        .section .zp.bss,"aw",@nobits
        .globl  boot_x, rx_dst, rx_cnt, rx_crc, rx_dr
boot_x: .zero   1
zp_a:   .zero   2
rx_dst: .zero   2
rx_cnt: .zero   2
rx_crc: .zero   2
rx_dr:  .zero   2

        .section .bss,"aw",@nobits
        .globl  run_in, run_out, run_addr, out_buf, out_len, out_lost, go_n, go_vec, run_active, csw_save
run_in: .zero   3                       ; A, X, Y to give the program
run_out:.zero   4                       ; A, X, Y, P it left
run_addr:.zero  2
run_sp: .zero   1
csw_save:.zero  2
run_active:.zero 1                      ; a program is running: a reset puts CSW back
oc_a:   .zero   1
out_len:.zero   2
out_lost:.zero  2
go_n:   .zero   1
go_vec: .zero   2
zp_copy:.zero   64
out_buf:.zero   BN_OUT_MAX
