; LLVM-MOS startup for maux 1.0 (ABI: maux docs/SYSCALL.md items 11, 13).
; Entry at $0800; ARGC at $0200, argv pointers at $0201, strings high-bit.

.section .maux_entry,"ax",@progbits
        jmp     _start

; Warm respawn: maux may restart this program in its old bank without
; reloading the image (maux src/kernel/lazyfree.s). A cold start saves
; .data to .maux_datasave (link.ld); a warm one restores it first.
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

; After the common init (stack 100, zp data / bss 200): strip bit 7 from
; the argv strings so C sees plain ASCII.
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
4:      jsr     maux_envinit    ; environment table, argv[argc] = NULL

; main(int argc, char **argv): argc in A/X, argv in __rc2/__rc3.
.section .call_main,"ax",@progbits
        lda     #$01
        sta     __rc2
        lda     #$02
        sta     __rc3
        lda     $0200
        ldx     #0
        jsr     main
        jmp     exit            ; status in A/X: atexit, stdio flush, _Exit

; unsigned char maux_syscall(unsigned char call, void *parm)
; call in A, parm in __rc2/__rc3; returns 0 or the error code.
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

; unsigned maux_syscall_a(unsigned char call, void *parm)
; returns A in the low byte, carry in bit 8.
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
