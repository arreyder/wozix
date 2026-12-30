; mem_asm.S -- one byte of main memory or another RamWorks bank, from a
; process that runs in its own aux bank (A2-876).
;
; A process executes from aux with ZP, stack and $D000-$FFFF in aux too, so
; any switch that shows other memory also moves the code under it. So:
;
;   * switch ZP/stack to main (ALTZP). That does not move $0200-$BFFF, where
;     this routine runs; from here it uses absolute addresses only, never
;     zero page or the stack.
;   * copy a short stub into main page 1 and jump to it. Page 1 now follows
;     ALTZP, not RAMRD, RAMWRT or $C073, so the stub stays put while those
;     move. It does one access and puts all three back.
;
; Interrupts are off throughout. Main page 1 above $0180 is the kernel's
; stack, which it resets to $FF on every entry, so nothing there is live
; while a process runs ($0100-$017F holds the kernel's copy code: leave it).
;
; unsigned char mx_access(void) -- inputs in mx_addr, mx_bank, mx_own,
; mx_main (nonzero: main memory), mx_write, mx_value. Returns the byte.

MX_AT      = $01C0              ; the stub's home in main page 1

CLR80STORE = $C000
SET80STORE = $C001
ALTZPOFF   = $C008
ALTZPON    = $C009
RD80STORE  = $C018
RWBANK     = $C073

.section .bss
.globl mx_addr
.globl mx_bank
.globl mx_own
.globl mx_main
.globl mx_write
.globl mx_value
mx_addr:   .space 2
mx_bank:   .space 1
mx_own:    .space 1
mx_main:   .space 1
mx_write:  .space 1
mx_value:  .space 1
mx_80:     .space 1

.section .text.mx_access,"ax",@progbits
.globl mx_access
mx_access:
        php
        sei
        cld
        lda     RD80STORE       ; with 80STORE on, PAGE2 would steer
        sta     mx_80           ; $0400-$07FF instead of RAMRD/RAMWRT
        sta     CLR80STORE
        sta     ALTZPOFF
        ldx     #mx_stub_end - mx_stub - 1
mx_copy:
        lda     mx_stub,x
        sta     MX_AT,x
        dex
        bpl     mx_copy
        lda     mx_main         ; main: RAMRD/RAMWRT off ($C002/$C004),
        beq     mx_aux          ; else the stub's aux defaults stand
        lda     #$02
        sta     MX_AT + (mx_rd - mx_stub) + 1
        lda     #$04
        sta     MX_AT + (mx_wr - mx_stub) + 1
mx_aux:
        lda     mx_bank
        sta     MX_AT + (mx_tb - mx_stub) + 1
        lda     mx_own
        sta     MX_AT + (mx_ob - mx_stub) + 1
        lda     mx_value
        sta     MX_AT + (mx_val - mx_stub) + 1
        lda     mx_addr
        sta     MX_AT + (mx_op - mx_stub) + 1
        lda     mx_addr + 1
        sta     MX_AT + (mx_op - mx_stub) + 2
        lda     mx_write
        beq     mx_go
        lda     #$8D            ; sta abs
        sta     MX_AT + (mx_op - mx_stub)
mx_go:
        jmp     MX_AT

mx_back:
        sta     mx_value
        sta     ALTZPON
        lda     mx_80
        bpl     mx_done
        sta     SET80STORE
mx_done:
        plp
        lda     mx_value
        ldx     #0
        rts

; The stub. Position independent but for the jmp back.
mx_stub:
mx_rd:  sta     $C003           ; RAMRD
mx_wr:  sta     $C005           ; RAMWRT
mx_tb:  ldx     #0              ; target bank
        stx     RWBANK
mx_val: lda     #0
; written as bytes: the assembler would shorten `lda $0000` to zero page,
; and the patched address would run into the next instruction
mx_op:  .byte   $ad, $00, $00   ; lda abs (patched; $8D, sta, for a write)
mx_ob:  ldx     #0              ; our bank
        stx     RWBANK
        sta     $C005
        sta     $C003
        jmp     mx_back
mx_stub_end:
