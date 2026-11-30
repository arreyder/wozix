; LLVM-MOS startup for maux 1.0 (ABI: maux docs/SYSCALL.md items 11, 13).
; Entry at $0800; ARGC at $0200, argv pointers at $0201, strings high-bit.

.section .maux_entry,"ax",@progbits
        jmp     _start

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
