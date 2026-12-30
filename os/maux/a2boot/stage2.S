; stage2.S -- a2boot's entry and the routines that must be assembly (A2-878).
; NMOS 6502 instructions only: this code has to run far enough on a plain
; 6502 to say that maux needs a 65C02.
;
; Arguments are passed in the variables declared in main.c, not registers.

        .zeropage __rc0, __rc1

RAMRDOFF  = $C002
RAMRDON   = $C003
RAMWRTOFF = $C004
RAMWRTON  = $C005
RWBANK    = $C073

; zero page the C code and these routines use: saved around firmware calls
ZP_FIRST  = $60
ZP_COUNT  = $40

P1_PEEK   = $0100               ; page 1 is governed by ALTZP, not RAMRD, so
P1_TEST   = $0110               ; these stay put while aux memory is read

; ---------------------------------------------------------------- entry
        .section .header,"ax",@progbits
        .byte   'A', '2', 'S', '2'      ; stage 1 checks this
        .globl  _start
_start:
        sei
        cld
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
halt:
        jmp     halt

        .section .zp.bss,"aw",@nobits
zp_a:   .zero   2
zp_b:   .zero   2
zp_n:   .zero   2
zp_c:   .zero   2

; ---------------------------------------------------------------- SmartPort
; ReadBlock of sector sp_lba into sp_buf through sp_vec; sp_err = 0 or the
; firmware's error. The unit is sp_unit.
        .section .text.sp_call,"ax",@progbits
; Cold transfer to the slot-6 controller ROM. Main memory and page 1 are
; selected before resetting the hardware stack. No interrupt source is armed.
        .globl disk2_boot
disk2_boot:
        sei
        cld
        sta $C002               ; RAMRD main
        sta $C004               ; RAMWRT main
        sta $C008               ; ALTZP main
        sta $C006               ; slot ROMs, not internal Cx ROM
        sta $C000               ; 80STORE off
        sta $C00C               ; 40 columns
        bit $C051               ; text mode
        bit $C054               ; page 1
        bit $C082               ; motherboard ROM above $D000
        ldx #$FF
        txs
        ldx #$60
        jmp $C600

        .globl  sp_call
sp_call:
        ldx     #ZP_COUNT-1
save_zp:
        lda     ZP_FIRST,x
        sta     zpsave,x
        dex
        bpl     save_zp
        lda     sp_lba
        sta     sp_blk
        lda     sp_lba+1
        sta     sp_blk+1
        lda     sp_buf
        sta     sp_bufp
        lda     sp_buf+1
        sta     sp_bufp+1
        lda     sp_unit
        sta     sp_prm_unit
        jsr     sp_go                   ; the firmware takes the three bytes
        .globl  sp_inline
sp_inline:
        .byte   $01                     ; ReadBlock
        .word   sp_params
        bcs     sp_failed
        lda     #0
        beq     sp_done
sp_failed:
        tax
        bne     sp_done
        lda     #$FF
sp_done:
        sta     sp_err
        cld
        sei
        ldx     #ZP_COUNT-1
restore_zp:
        lda     zpsave,x
        sta     ZP_FIRST,x
        dex
        bpl     restore_zp
        rts
sp_go:
        jmp     (sp_vec)

        .section .data.sp_params,"aw",@progbits
sp_params:
        .byte   3
sp_prm_unit:
        .byte   1
sp_bufp:
        .word   0
sp_blk:
        .byte   0, 0, 0

        .section .bss.zpsave,"aw",@nobits
zpsave: .zero   ZP_COUNT

; ---------------------------------------------------------------- aux memory
; All with interrupts off (they are off throughout the loader). The caller
; selects the RamWorks bank.

; aux_put: *aux(g_addr) = g_val. A write needs only RAMWRT, which does not
; move the code.
        .section .text.aux_put,"ax",@progbits
        .globl  aux_put
aux_put:
        lda     g_addr
        sta     zp_a
        lda     g_addr+1
        sta     zp_a+1
        lda     g_val
        ldy     #0
        sta     RAMWRTON
        sta     (zp_a),y
        sta     RAMWRTOFF
        rts

; aux_get: g_val = *aux(g_addr), through the page-1 reader.
        .section .text.aux_get,"ax",@progbits
        .globl  aux_get
aux_get:
        lda     g_addr
        sta     zp_a
        lda     g_addr+1
        sta     zp_a+1
        ldy     #0
        jsr     P1_PEEK
        sta     g_val
        rts

; aux_copy: g_len bytes from main g_src to aux g_addr of bank g_val.
        .section .text.aux_copy,"ax",@progbits
        .globl  aux_copy
aux_copy:
        lda     g_src
        sta     zp_a
        lda     g_src+1
        sta     zp_a+1
        lda     g_addr
        sta     zp_b
        lda     g_addr+1
        sta     zp_b+1
        lda     g_len
        sta     zp_n
        lda     g_len+1
        sta     zp_n+1
        lda     g_val
        cmp     #$FF
        bne     copy_bank
        ; $FF = the Apple Language Card bank 1 window ($D000-$DFFF):
        ; $C08B reads RAM and enables writes. RAMWRT governs $0200-$BFFF
        ; only, so the loop's stores reach the card either way; restore ROM
        ; at the end. The loader runs with interrupts off.
        lda     $C08B           ; READ: a store does not throw the switch
        lda     $C08B
        jmp     copy_go
copy_bank:
        sta     RWBANK
copy_go:
        ldy     #0
copy_loop:
        lda     zp_n
        ora     zp_n+1
        beq     copy_done
        lda     (zp_a),y
        sta     RAMWRTON
        sta     (zp_b),y
        sta     RAMWRTOFF
        inc     zp_a
        bne     copy_dst
        inc     zp_a+1
copy_dst:
        inc     zp_b
        bne     copy_count
        inc     zp_b+1
copy_count:
        lda     zp_n
        bne     copy_dec
        dec     zp_n+1
copy_dec:
        dec     zp_n
        jmp     copy_loop
copy_done:
        lda     g_val
        cmp     #$FF
        bne     copy_out
        lda     $C082           ; READ: back to ROM
copy_out:
        lda     #0
        sta     RWBANK
        rts

; test_page: test and restore page g_addr+1, of aux memory (current bank) if
; g_val is nonzero, else of main. g_val = 0 on pass.
        .section .text.test_page,"ax",@progbits
        .globl  test_page
test_page:
        lda     #0
        sta     zp_a
        lda     g_addr+1
        sta     zp_a+1
        ; main: switch "off" instead of "on" ($C002/$C004)
        ldx     #<RAMRDOFF
        ldy     #<RAMWRTOFF
        lda     g_val
        beq     test_set
        ldx     #<RAMRDON
        ldy     #<RAMWRTON
test_set:
        stx     P1_TEST + (t_rd - t_start) + 1
        sty     P1_TEST + (t_wr - t_start) + 1
        jsr     P1_TEST
        sta     g_val
        rts

; page1_install: copy the two routines below where they run.
        .section .text.page1_install,"ax",@progbits
        .globl  page1_install
page1_install:
        ldx     #peek_end - peek_start - 1
inst_peek:
        lda     peek_start,x
        sta     P1_PEEK,x
        dex
        bpl     inst_peek
        ldx     #t_end - t_start - 1
inst_test:
        lda     t_start,x
        sta     P1_TEST,x
        dex
        bpl     inst_test
        rts

; position independent: run from page 1
        .section .rodata.page1,"a",@progbits
peek_start:
        sta     RAMRDON
        lda     (zp_a),y
        sta     RAMRDOFF
        rts
peek_end:

t_start:
t_rd:   sta     RAMRDON                 ; operands patched by test_page
t_wr:   sta     RAMWRTON
        ldy     #0
t_byte: lda     (zp_a),y
        tax
        lda     #$55
        sta     (zp_a),y
        cmp     (zp_a),y
        bne     t_bad
        lda     #$AA
        sta     (zp_a),y
        cmp     (zp_a),y
        bne     t_bad
        txa
        sta     (zp_a),y
        iny
        bne     t_byte
        lda     #0
        beq     t_out
t_bad:  txa
        sta     (zp_a),y
        lda     #1
t_out:  sta     RAMRDOFF
        sta     RAMWRTOFF
        rts
t_end:

; ---------------------------------------------------------------- handoff
; jump_kernel: move the parked segments (list at MOVES, bank g_val) into
; place from page 1, set the state a2boot.h promises, and jmp (g_addr).
MOVES     = $0180

        .section .text.jump_kernel,"ax",@progbits
        .globl  jump_kernel
jump_kernel:
        sei
        cld
        ldx     #$FF
        txs
        sta     RAMRDOFF
        sta     RAMWRTOFF
        sta     $C008                   ; main ZP and stack
        sta     $C000                   ; 80STORE off
        ; A2-1108/A2-4230: publish the placement in main zero page -- $52 the
        ; live bulk bank, $53 the tmpfs ($FF = none, never 0: X=0 is COPYIN),
        ; $54 the VFS, $55 the dedicated kernel extension bank ($FF below 9
        ; banks, A2K_KEXT_MIN_BANKS).  g_val is the
        ; parking bank, banks-2 -- bank 0 on a one-bank machine, where the
        ; VFS is the same bank 0 (P6.10); everywhere else the VFS is the
        ; top bank (banks-1), the tmpfs banks-3 (A2K_TMPFS_BANKS and up) and
        ; the KEXT bank banks-4 (A2K_KEXT_MIN_BANKS and up).  The kernel's
        ; probe and the VFS's page-1 windows read them; ALTZP is main until
        ; the kernel sets it.
        lda     g_val
        beq     zp_one          ; one aux bank: the VFS is bank 0
        clc
        adc     #1              ; the VFS, banks-1
zp_one: sta     $54
        sta     $52
        ldx     #$FF            ; A2K_TMPFS_NONE: never a P1 vector index
        cmp     #7              ; banks-3 >= 5, i.e. banks >= 8
        bcc     zp_skip
        sec
        sbc     #2
        tax
zp_skip:stx     $53
        ldx     #$FF            ; A2K_KEXT_NONE: bank unreachable below 9
        lda     $54             ; VFS = banks-1 (0 on one bank)
        cmp     #8              ; VFS >= 8 <=> banks >= 9
        bcc     zp_kext
        sbc     #3              ; (banks-1)-3 = banks-4
        tax
zp_kext:stx     $55
        lda     g_addr                  ; the entry, out of reach of the moves
        sta     zp_n
        lda     g_addr+1
        sta     zp_n+1
        ldx     #mv_end - mv_start - 1
inst_move:
        lda     mv_start,x
        sta     $0100,x
        dex
        cpx     #$FF
        bne     inst_move
        lda     g_val
        sta     RWBANK
        jmp     $0100

; Position independent but for its own absolute operands, which are page 1
; and zero page. Reads the parking bank (RAMRD aux), writes main.
        .section .rodata.mover,"a",@progbits
mv_start:
        sta     RAMRDON
        ldx     #0
mv_next:
        lda     MOVES,x                 ; src
        sta     zp_a
        lda     MOVES+1,x
        sta     zp_a+1
        lda     MOVES+2,x               ; dst
        sta     zp_b
        lda     MOVES+3,x
        sta     zp_b+1
        ldy     MOVES+4,x               ; len
        sty     zp_c
        lda     MOVES+5,x
        sta     zp_c+1
        ora     zp_c
        beq     mv_done
        ldy     #0
mv_byte:
        lda     (zp_a),y
        sta     (zp_b),y
        inc     zp_a
        bne     mv_dst
        inc     zp_a+1
mv_dst: inc     zp_b
        bne     mv_len
        inc     zp_b+1
mv_len: lda     zp_c
        bne     mv_dec
        dec     zp_c+1
mv_dec: dec     zp_c
        lda     zp_c
        ora     zp_c+1
        bne     mv_byte
        txa
        clc
        adc     #6
        tax
        bne     mv_next
mv_done:
        sta     RAMRDOFF
        lda     #0
        sta     RWBANK
        bit     $C082                   ; ROM at $D000-$FFFF
        bit     $C010                   ; drop any key
        jmp     (zp_n)
mv_end:
