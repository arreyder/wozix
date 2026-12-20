; cogs6_crt.S -- A2-2368: cogs6 payload entry at $4000 (a2pxe jumps to the first byte with
; X = boot slot * 16, as for a2nbd; BC_CHAIN kind 2 enters it the same way). Minimal crt:
; sei/cld, hardware stack, soft stack pointer, bss clear, then main. No SmartPort/ProDOS
; dispatch entries: those are a2nbd's, and this payload is entered, not called.

        .zeropage __rc0, __rc1

        .section .header,"ax",@progbits
        .globl  cogs6_start
cogs6_start:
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

        .section .zp.bss,"aw",@nobits
        .globl  boot_x
boot_x: .zero   1
zp_a:   .zero   2
