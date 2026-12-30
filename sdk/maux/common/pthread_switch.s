; pthread_switch.s -- A2-1622 guest cooperative switch (LLVM-MOS asm).
; Called from pthread.c pthread_platform_switch() with the globals
; _pthread_switch_cur/_next already set. Exchanges, in order:
;   1. hardware SP byte and __rc0/__rc1 soft-stack pointer into/out
;      of the current/next TCB (offsets 0,1,2),
;   2. the LIVE hardware-stack slice (bytes SP+1..$FF of $0100) to
;      the current TCB's slice image (offset 14) and back in,
; then TXS and RTS — the RTS pulls the restored return address, so
; control resumes inside the next thread's pthread_yield() call.
; Offset audit (A2-3963/A2-3969, pinned by _Static_assert in
; pthread.c): hw_sp=0, soft_lo=1, soft_hi=2, hw_slice=14, rc_spill=16
; (decimal TCB offsets). The rc_spill source/destination ZP address
; $14 is __rc20's cell — a different address space from TCB offset
; 16; the ZP cells are referenced symbolically (__rc0/__rc20...)
; so the assembler/linker owns the mapping (A2-3978).
; No softswitch (BANKSEL/ALTZP/LC) is touched. Scratch lives in the
; LLVM-MOS caller-saved imaginary registers __rc2..__rc6, guaranteed
; free across the C call (A2-3977 KERN-02); never raw $F0-$F4, which
; belong to the kernel/liba .zp span ($E0-$FF). TXS installs next's
; hardware SP before the restore loops, so a timer IRQ during .Lin /
; .Lrs pushes strictly below next's restored stack (KERN-01).
        .section .text._pthread_switch_asm,"ax",@progbits
        .globl _pthread_switch_asm
_pthread_switch_asm:
        lda   _pthread_switch_cur
        sta   __rc2
        lda   _pthread_switch_cur+1
        sta   __rc3
        tsx
        stx   __rc4                ; X = current hw SP
        ldy   #0
        txa
        sta   (__rc2),y            ; cur->hw_sp
        lda   __rc0
        ldy   #1
        sta   (__rc2),y            ; cur->soft_lo
        lda   __rc1
        ldy   #2
        sta   (__rc2),y            ; cur->soft_hi
        ldy   #16
        ldx   #0
.Lsv:   lda   __rc20,x
        sta   (__rc2),y            ; cur->rc_spill = rc20..rc31
        inx
        iny
        cpx   #12
        bne   .Lsv
        ldy   #14
        lda   (__rc2),y
        sta   __rc5
        iny
        lda   (__rc2),y
        sta   __rc6                ; __rc5 = cur->hw_slice
        ldx   __rc4
        inx
        txa
        tay
.Lout:  lda   $0100,x
        sta   (__rc5),y
        inx
        iny
        bne   .Lout
        lda   _pthread_switch_next
        sta   __rc2
        lda   _pthread_switch_next+1
        sta   __rc3
        ldy   #1
        lda   (__rc2),y
        sta   __rc0
        ldy   #2
        lda   (__rc2),y
        sta   __rc1                ; soft SP = next's
        ldy   #14
        lda   (__rc2),y
        sta   __rc5
        iny
        lda   (__rc2),y
        sta   __rc6                ; __rc5 = next->hw_slice
        ldy   #0
        lda   (__rc2),y
        tax
        txs                      ; KERN-01: install next SP BEFORE .Lin/.Lrs
        inx
        txa
        tay
.Lin:   lda   (__rc5),y
        sta   $0100,x
        inx
        iny
        bne   .Lin
        ldy   #16
        ldx   #0
.Lrs:   lda   (__rc2),y
        sta   __rc20,x             ; rc20..rc31 = next->rc_spill
        inx
        iny
        cpx   #12
        bne   .Lrs
        rts                      ; SP already = next->hw_sp (TXS above)

; _pthread_soft_sp_get_lo/hi: read the LLVM-MOS soft-stack pointer
; cells symbolically (A2-3978). Return the byte in A.
        .globl _pthread_soft_sp_get_lo
_pthread_soft_sp_get_lo:
        lda   __rc0
        rts
        .globl _pthread_soft_sp_get_hi
_pthread_soft_sp_get_hi:
        lda   __rc1
        rts
