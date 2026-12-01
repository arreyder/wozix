; LLVM-MOS startup with Language Card ($D000-$FEFF) overlay for large maux 1.0
; programs (used when MAUX_LC=1 with sdk/maux/llvm-mos/link-lc.ld).
; Entry at $0800; ARGC at $0200, argv pointers at $0201, strings high-bit.

.section .maux_entry,"ax",@progbits
        jmp     _start

; 8-byte overlay build signature placed BOTH at $D000 (.lc.sig, start of .lc)
; and in low .rodata (__maux_lc_sig_ref). Startup verifies LC contents directly
; against __maux_lc_sig_ref instead of trusting a RAM flag (L5), and msh's
; fork-time reload checks the same signature after reading from disk (L3).
.section .lc.sig,"a",@progbits
.global __maux_lc_sig_lc
__maux_lc_sig_lc:
        .byte   0x4d, 0x4c, 0x43, 0x31  ; "MLC1"
        .long   __maux_lc_build_id

.section .rodata.maux_lc_sig,"a",@progbits
.global __maux_lc_sig_ref
__maux_lc_sig_ref:
        .byte   0x4d, 0x4c, 0x43, 0x31  ; "MLC1"
        .long   __maux_lc_build_id
__maux_lc_fail_st:
        .byte   126

; Copy .lc from its cold-load LMA (__maux_lc_lma in $0800-$BDFF) into process
; Language Card RAM ($D000-$FEFF, $C08B) whenever LC does not already carry
; this binary's signature, BEFORE .data save (.init.050) and .bss zeroing
; (.init.200) overlay the low copy. If LC lacks the signature AND the low
; cold-load copy no longer holds the signature (corrupt warm respawn), exit 126.
.section .init.020,"ax",@progbits
        lda     $c08b                   ; LC bank read+write enable (double read)
        lda     $c08b
        ldy     #7
1:      lda     __maux_lc_vma,y
        cmp     __maux_lc_sig_ref,y
        bne     6f
        dey
        bpl     1b
        bmi     5f                      ; LC already holds this exact overlay
6:      ldy     #7
7:      lda     __maux_lc_lma,y
        cmp     __maux_lc_sig_ref,y
        bne     8f                      ; low copy overwritten -> refuse to jump
        dey
        bpl     7b
        lda     #<__maux_lc_lma
        sta     __rc2
        lda     #>__maux_lc_lma
        sta     __rc3
        lda     #<__maux_lc_vma
        sta     __rc4
        lda     #>__maux_lc_vma
        sta     __rc5
        ldx     #>__maux_lc_size
        ldy     #0
        cpx     #0
        beq     3f
2:      lda     (__rc2),y
        sta     (__rc4),y
        iny
        bne     2b
        inc     __rc3
        inc     __rc5
        dex
        bne     2b
3:      cpy     #<__maux_lc_size
        beq     5f
        lda     (__rc2),y
        sta     (__rc4),y
        iny
        bne     3b
        beq     5f
8:      lda     #<__maux_lc_fail_st
        ldx     #>__maux_lc_fail_st
        ldy     #2                      ; SYS_EXIT(126)
        jsr     $ff00
9:      jmp     9b
5:

; Warm respawn: save .data to .maux_datasave on cold start, restore on warm.
.section .data.maux_warm,"aw",@progbits
__maux_warm:
        .byte   0
.section .init.050,"ax",@progbits
        lda     #<__maux_data
        ldx     #>__maux_data
        ldy     __maux_warm
        bne     1f
        sta     __rc2                   ; cold: .data -> save
        stx     __rc3
        lda     #<__maux_datasave
        sta     __rc4
        lda     #>__maux_datasave
        sta     __rc5
        jmp     2f
1:      sta     __rc4                   ; warm: save -> .data
        stx     __rc5
        lda     #<__maux_datasave
        sta     __rc2
        lda     #>__maux_datasave
        sta     __rc3
2:      ldx     #>__data_size
        ldy     #0
        cpx     #0
        beq     4f
3:      lda     (__rc2),y
        sta     (__rc4),y
        iny
        bne     3b
        inc     __rc3
        inc     __rc5
        dex
        bne     3b
4:      cpy     #<__data_size
        beq     5f
        lda     (__rc2),y
        sta     (__rc4),y
        iny
        bne     4b
5:      lda     #1
        sta     __maux_warm

; Strip bit 7 from argv strings and initialize maux environment table.
.section .init.300,"ax",@progbits
        ldx     #0
1:      txa
        lsr
        cmp     $0200
        bcs     4f
        lda     $0201,x
        sta     __rc2
        lda     $0202,x
        sta     __rc3
        ldy     #0
2:      lda     (__rc2),y
        beq     3f
        and     #$7f
        sta     (__rc2),y
        iny
        bne     2b
3:      inx
        inx
        bne     1b
4:      jsr     maux_envinit

.section .call_main,"ax",@progbits
        lda     #$01
        sta     __rc2
        lda     #$02
        sta     __rc3
        lda     $0200
        ldx     #0
        jsr     main
        jmp     exit

.section .text.maux_syscall,"ax",@progbits
.globl maux_syscall
maux_syscall:
        tay
        lda     __rc2
        ldx     __rc3
        jsr     $ff00
        bcs     1f
        lda     #0
1:      rts

.section .text.maux_syscall_a,"ax",@progbits
.globl maux_syscall_a
maux_syscall_a:
        tay
        lda     __rc2
        ldx     __rc3
        jsr     $ff00
        ldx     #0
        bcc     1f
        inx
1:      rts
