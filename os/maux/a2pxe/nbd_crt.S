; nbd_crt.S -- A2-938: a2nbd's entry, its two block-device entries (SmartPort style and ProDOS
; style, a2nbd.h) and the receive loop. a2pxe jumps to the first byte with X = slot * 16.
; Everything the shims need is in RAM at known places: they are called by code that is not a2nbd
; (a2boot's stage 2), with whatever is in the registers and zero page.

        .zeropage __rc0, __rc1

        .section .header,"ax",@progbits
        .globl  nbd_start
nbd_start:                              ; NBD_BASE + 0
        jmp     nbd_init
        .globl  nbd_sp
nbd_sp: jmp     sp_shim                 ; NBD_BASE + 3
        .globl  nbd_pd
nbd_pd: jmp     pd_shim                 ; NBD_BASE + 6

nbd_init:
        sei
        cld
        stx     boot_x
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

; ---- the SmartPort entry ----------------------------------------------------------------------
; JSR sp_shim; .byte cmd; .word list. The return address on the stack points at the last byte
; of the JSR: the three bytes after it are the command and the list, and the code goes on at the
; fourth.
        .section .text.sp_shim,"ax",@progbits
        .globl  sp_shim
sp_shim:
        pla
        sta     ret_lo
        sta     fetch+1
        pla
        sta     ret_hi
        sta     fetch+2
        ldy     #1
fetch:  lda     $FFFF,y                 ; (patched: the return address)
        sta     s_inline-1,y
        iny
        cpy     #4
        bne     fetch
        jsr     zp_save
        lda     #<__shim_stack
        sta     __rc0
        lda     #>__shim_stack
        sta     __rc1
        jsr     sp_dispatch
        sta     s_err
        jsr     zp_restore
        lda     ret_lo                  ; on to the instruction after the three bytes
        clc
        adc     #3
        tax
        lda     ret_hi
        adc     #0
        pha
        txa
        pha
        lda     s_err
        cmp     #1                      ; carry set if A is not 0
        rts

; ---- the ProDOS block-device entry ---------------------------------------------------------------
        .section .text.pd_shim,"ax",@progbits
        .globl  pd_shim
pd_shim:
        lda     $42
        sta     p_cmd
        lda     $43
        sta     p_unit
        lda     $44
        sta     p_buf
        lda     $45
        sta     p_buf+1
        lda     $46
        sta     p_blk
        lda     $47
        sta     p_blk+1
        jsr     zp_save
        lda     #<__shim_stack
        sta     __rc0
        lda     #>__shim_stack
        sta     __rc1
        jsr     pd_dispatch
        sta     s_err
        jsr     zp_restore
        ldx     p_xy
        ldy     p_xy+1
        lda     s_err
        cmp     #1
        rts

        .section .text.zp_save,"ax",@progbits
zp_save:
        ldx     #$3F
zs:     lda     $60,x
        sta     zp_copy,x
        dex
        bpl     zs
        rts

zp_restore:
        ldx     #$3F
zr:     lda     zp_copy,x
        sta     $60,x
        dex
        bpl     zr
        rts

; The way out (a2pxe's): back to a 40-column text screen, then the Monitor or Applesoft.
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

; Hand over to code at (go_vec) with X = go_x (a2boot's stage 2: $0C04, X = slot * 16).
        .section .text.go,"ax",@progbits
        .globl  go_stage2
go_stage2:
        sei
        cld
        ldx     #$FF
        txs
        ldx     go_x
        jmp     (go_vec)

; ---- tables and the receive loop (as a2pxe's: crt.S there) --------------------------------------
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

; rx_pull_crc: rx_cnt bytes from the W5100's data port (rx_dr) to (rx_dst), through the CRC-16
; in rx_crc. The port's address is patched into the two loads. Destroys A, X, Y.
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

; ---- variables --------------------------------------------------------------------------------
        .section .zp.bss,"aw",@nobits
        .globl  boot_x, rx_dst, rx_cnt, rx_crc, rx_dr
boot_x: .zero   1
zp_a:   .zero   2
rx_dst: .zero   2
rx_cnt: .zero   2
rx_crc: .zero   2
rx_dr:  .zero   2

        .section .bss,"aw",@nobits
        .globl  s_inline, s_err, p_cmd, p_unit, p_buf, p_blk, p_xy, go_vec, go_x, zp_copy
ret_lo: .zero   1
ret_hi: .zero   1
s_inline: .zero 3                       ; command, list (lo, hi) of the SmartPort call
s_err:  .zero   1
p_cmd:  .zero   1                       ; the ProDOS call
p_unit: .zero   1
p_buf:  .zero   2
p_blk:  .zero   2
p_xy:   .zero   2                       ; X, Y to give back (the block count of a status)
go_vec: .zero   2
go_x:   .zero   1
zp_copy:.zero   64                      ; $60-$9F, saved around a call from outside

; ---- the self-test calls the entries the way another program would ------------------------------
        .section .text.test_calls,"ax",@progbits
        .globl  call_sp, call_pd
call_sp:                                ; t_cmd, t_list: a SmartPort call; t_err = A, t_c = carry
        lda     t_cmd
        sta     sp_cmd_byte
        jsr     nbd_sp
sp_cmd_byte:
        .byte   1                       ; (patched with t_cmd)
        .word   t_list
        sta     t_err
        lda     #0
        rol     a                       ; carry into bit 0
        sta     t_c
        rts

call_pd:                                ; t_pd: $42..$47 loaded from it, t_err, t_c, t_x, t_y out
        ldx     #5
cp:     lda     t_pd,x
        sta     $42,x
        dex
        bpl     cp
        jsr     nbd_pd
        sta     t_err
        stx     t_x
        sty     t_y
        lda     #0
        rol     a
        sta     t_c
        rts

        .section .bss,"aw",@nobits
        .globl  t_cmd, t_list, t_pd, t_err, t_c, t_x, t_y
t_cmd:  .zero   1
t_list: .zero   7                       ; the SmartPort parameter list
t_pd:   .zero   6                       ; $42 command, $43 unit, $44/$45 buffer, $46/$47 block
t_err:  .zero   1
t_c:    .zero   1
t_x:    .zero   1
t_y:    .zero   1
