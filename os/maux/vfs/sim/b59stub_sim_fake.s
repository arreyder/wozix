; b59stub_sim_fake.s -- A2-579: mos-sim stand-ins for the Bank-59 stubs.
;
; The real b59stub.s calls P1_MAINCALL ($0148, page 1) for every Main access.
; mos-sim has no banked memory and no soft switches, so the harness assembles
; the REAL, UNMODIFIED b59stub.s with
;     -Wa,--defsym,P1_MAINCALL=0x0300   (where this file's dispatcher lands)
;     -Wa,--defsym,SP_BOUNCE=0x0A00     (where this file's bounce buffer lands)
; (both are the stub's own `.ifndef` hooks) and this file supplies those two
; targets plus the scratch-preservation probe. Everything under test -- the
; guards, the <=32 B chunking, the pointer/length progression, the closing gap
; and the register clobber set -- is the unmodified stub code.
;
; b59_sim_p1_maincall stands in for P1_MAINCALL + the page-1 vector table: it
; dispatches on X, records every call, and performs the flat-memory copy that
; COPYIN_ENTRY/COPYOUT_ENTRY would perform. For the SmartPort vectors it reads
; the block from $08-$0A exactly as vfsp1_asm.s's up_args does, so a wrong
; block high byte is directly observable. It clobbers A/X/Y only, the same set
; as the real P1_MAINCALL.
;
; Each call appends one slot to the per-field arrays below, indexed by the call
; number b59_sim_log_n (0..LOG_MAX-1). One array per field keeps the indexing
; an 8-bit `abs,X` store: a 12-byte stride would need a 16-bit pointer, and an
; 8-bit 12*i index overflows past 21 entries (the 1024-byte chunk test needs
; 33). Fields: vec, proc_lo/hi, main_lo/hi, len, blk_lo/mid/hi, err.
;
; b59_sim_probe(sel) sets $F7-$FC and $14-$1F to fixed patterns, calls the
; selected stub with the arguments in b59_sim_arg, and reports whether both
; survived (0 = both, 1 = rc20-rc31 changed, 2 = K_CPY_* changed). It restores
; rc20-rc31 before returning so its C caller stays well-formed.

        .set K_CPY_PROC, 0xf7
        .set K_CPY_MAIN, 0xf9
        .set K_CPY_LEN,  0xfb
        .set K_CPY_ERR,  0xfc
        .set ZR8,        0x08
        .set ZR9,        0x09
        .set ZR10,       0x0a

        .set P1X_COPYIN,  0
        .set P1X_COPYOUT, 2
        .set P1X_SPREAD,  4
        .set P1X_SPWRITE, 6

        .set LOG_MAX,    40

        .section .data,"aw",@progbits
        .globl b59_sim_log_n
        .globl b59_sim_fault
        .globl b59_sim_ret
        .globl b59_sim_dbg
        .globl b59_sim_obs
        .globl b59_sim_arg
        .globl b59_sim_bounce
        .globl b59_sim_l_vec
        .globl b59_sim_l_proc_lo
        .globl b59_sim_l_proc_hi
        .globl b59_sim_l_main_lo
        .globl b59_sim_l_main_hi
        .globl b59_sim_l_len
        .globl b59_sim_l_blk_lo
        .globl b59_sim_l_blk_mid
        .globl b59_sim_l_blk_hi
        .globl b59_sim_l_err
b59_sim_log_n:  .byte 0
b59_sim_fault:  .byte 0
b59_sim_ret:    .byte 0
b59_sim_dbg:    .byte 0
b59_sim_obs:    .zero 2
b59_sim_sel:    .byte 0
b59_sim_res:    .byte 0
b59_sim_vec:    .byte 0
b59_sim_arg:    .zero 8
b59_sim_l_vec:      .zero LOG_MAX
b59_sim_l_proc_lo:  .zero LOG_MAX
b59_sim_l_proc_hi:  .zero LOG_MAX
b59_sim_l_main_lo:  .zero LOG_MAX
b59_sim_l_main_hi:  .zero LOG_MAX
b59_sim_l_len:      .zero LOG_MAX
b59_sim_l_blk_lo:   .zero LOG_MAX
b59_sim_l_blk_mid:  .zero LOG_MAX
b59_sim_l_blk_hi:   .zero LOG_MAX
b59_sim_l_err:      .zero LOG_MAX

; SP_BOUNCE points here (0x0A00, fixed by b59stub_sim.ld).
        .section .sim_bounce,"aw",@nobits
        .globl b59_sim_bounce
b59_sim_bounce: .zero 512

; P1_MAINCALL points here (0x0300, fixed by b59stub_sim.ld).
        .section .sim_p1,"ax",@progbits
        .globl b59_sim_p1_maincall
b59_sim_p1_maincall:
        stx     b59_sim_vec
        php
        pha
        phx
        phy
        ; ---- record ----
        ldx     b59_sim_log_n
        cpx     #LOG_MAX
        bcs     .Lrec_done
        lda     b59_sim_vec
        sta     b59_sim_l_vec,x
        lda     K_CPY_PROC
        sta     b59_sim_l_proc_lo,x
        lda     K_CPY_PROC+1
        sta     b59_sim_l_proc_hi,x
        lda     K_CPY_MAIN
        sta     b59_sim_l_main_lo,x
        lda     K_CPY_MAIN+1
        sta     b59_sim_l_main_hi,x
        lda     K_CPY_LEN
        sta     b59_sim_l_len,x
        lda     ZR8
        sta     b59_sim_l_blk_lo,x
        lda     ZR9
        sta     b59_sim_l_blk_mid,x
        lda     ZR10
        sta     b59_sim_l_blk_hi,x
        lda     K_CPY_ERR
        sta     b59_sim_l_err,x
        inc     b59_sim_log_n
.Lrec_done:
        ; ---- dispatch ----
        lda     b59_sim_vec
        cmp     #P1X_SPREAD
        beq     .Lspread
        cmp     #P1X_SPWRITE
        beq     .Lspwrite
        cmp     #P1X_COPYOUT
        beq     .Lcopyout
        jsr     .Laux_to_main
        bra     .Lret
.Lcopyout:
        jsr     .Lmain_to_aux
        bra     .Lret
.Lspread:
.Lspwrite:
        ; the real up_sp_read/up_sp_write touch no K_CPY_* cell; C is the
        ; driver result (spblk.inc), which is what the stub tests with bcs.
        lda     b59_sim_fault
        bne     .Lret_c1
        bra     .Lret_c0
.Lret:
        ply
        plx
        pla
        plp
        rts
.Lret_c0:
        ply
        plx
        pla
        plp
        clc
        rts
.Lret_c1:
        ply
        plx
        pla
        plp
        sec
        rts

        .section .text,"ax",@progbits

; ------------------------------------------------------------------
; COPYIN_ENTRY semantics: K_CPY_LEN bytes from (K_CPY_PROC) to (K_CPY_MAIN).
.Laux_to_main:
        lda     b59_sim_fault
        beq     1f
        lda     #1
        sta     K_CPY_ERR
        sec
        rts
1:      lda     K_CPY_LEN
        beq     3f
        ldy     #0
2:      lda     (K_CPY_PROC),y
        sta     (K_CPY_MAIN),y
        iny
        cpy     K_CPY_LEN
        bne     2b
3:      lda     #0
        sta     K_CPY_ERR
        clc
        rts

; ------------------------------------------------------------------
; COPYOUT_ENTRY semantics: K_CPY_LEN bytes from (K_CPY_MAIN) to (K_CPY_PROC).
.Lmain_to_aux:
        lda     b59_sim_fault
        beq     1f
        lda     #1
        sta     K_CPY_ERR
        sec
        rts
1:      lda     K_CPY_LEN
        beq     3f
        ldy     #0
2:      lda     (K_CPY_MAIN),y
        sta     (K_CPY_PROC),y
        iny
        cpy     K_CPY_LEN
        bne     2b
3:      lda     #0
        sta     K_CPY_ERR
        clc
        rts

; ------------------------------------------------------------------
; unsigned char b59_sim_probe(unsigned char sel)
;   sel 0 = b59_copy_in, 1 = b59_copy_out, 2 = b59_read_blk512,
;       3 = b59_write_blk512.
;   Arguments from b59_sim_arg: [0..1] rc2, [2..3] rc4, [4..5] rc6, [6] A, [7] X.
;   Returns 0 = K_CPY_* and rc20-rc31 both preserved, 1 = rc20-rc31 changed,
;   2 = K_CPY_* changed. The stub's own return value lands in b59_sim_ret.
        .globl b59_sim_probe
b59_sim_probe:
        sta     b59_sim_sel
        ; save rc20-rc31 (callee-saved for the C caller)
        ldx     #11
1:      lda     0x14,x
        pha
        dex
        bpl     1b
        ; seed the patterns: K_CPY_* = $A0+X, rc20-rc31 = $30+X. Built from
        ; immediates so the probe depends on no .data initialiser.
        ldx     #5
2:      txa
        clc
        adc     #$A0
        sta     K_CPY_PROC,x
        dex
        bpl     2b
        ldx     #11
3:      txa
        clc
        adc     #$30
        sta     0x14,x
        dex
        bpl     3b
        ; load the call arguments
        lda     b59_sim_arg+0
        sta     0x02
        lda     b59_sim_arg+1
        sta     0x03
        lda     b59_sim_arg+2
        sta     0x04
        lda     b59_sim_arg+3
        sta     0x05
        lda     b59_sim_arg+4
        sta     0x06
        lda     b59_sim_arg+5
        sta     0x07
        lda     b59_sim_arg+6
        ldx     b59_sim_arg+7
        ; call the selected stub
        ldy     b59_sim_sel
        cpy     #0
        beq     4f
        cpy     #1
        beq     5f
        cpy     #2
        beq     6f
        jsr     b59_write_blk512
        bra     7f
4:      jsr     b59_copy_in
        bra     7f
5:      jsr     b59_copy_out
        bra     7f
6:      jsr     b59_read_blk512
7:      sta     b59_sim_ret
        ; K_CPY_* restored?
        ldx     #5
8:      txa
        clc
        adc     #$A0
        cmp     K_CPY_PROC,x
        bne     10f
        dex
        bpl     8b
        ; rc20-rc31 untouched?
        ldx     #11
9:      txa
        clc
        adc     #$30
        cmp     0x14,x
        bne     11f
        dex
        bpl     9b
        lda     #0
        sta     b59_sim_res
        bra     12f
10:     lda     K_CPY_PROC,x
        sta     b59_sim_obs
        txa
        clc
        adc     #$A0
        sta     b59_sim_obs+1
        inx
        stx     b59_sim_dbg
        lda     #2
        sta     b59_sim_res
        bra     12f
11:     lda     0x14,x
        sta     b59_sim_obs
        txa
        clc
        adc     #$30
        sta     b59_sim_obs+1
        inx
        stx     b59_sim_dbg
        lda     #1
        sta     b59_sim_res
12:     ; restore rc20-rc31
        ldx     #0
13:     pla
        sta     0x14,x
        inx
        cpx     #12
        bne     13b
        lda     b59_sim_res
        rts
