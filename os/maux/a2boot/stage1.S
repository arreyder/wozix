; stage1.S -- block 0 of a Direct Minix Boot volume (A2-878). The card's
; boot ROM loads this to $0800 and jumps to $0801 with X = slot * 16. It
; loads stage 2 from the sectors the image builder recorded below and enters
; it. NMOS 6502 instructions only; at most 512 bytes.
;
; A2-1294: `bye -u N` chain-boots here with the card ROM's own conventions
; but the requested unit in the handoff (handoff.h). The unit is consumed
; below, before anything else: it selects the unit every read of this boot
; comes from, and the magic is cleared so the next Ctrl-Reset -- the card
; ROM loading unit 1 -- boots unit 1 again.
#include "handoff.h"

STAGE2     = $0C00
STAGE2_RUN = STAGE2 + 4
BOOTINFO   = $0300
MAXSECT    = 17                 ; stage 2 is at most 8.5 KiB
SCRLINE    = $07D0              ; row 23 of text page 1

ptr        = $06                ; two zero-page bytes no firmware claims

        .section .boot,"ax",@progbits
        .byte   $01             ; the ROM's block count / boot signature
        .globl  stage1
stage1:
        sei
        cld
        ; A2-1294: the `bye -u N` handoff. The kernel's chain-boot
        ; trampoline read block 0 of unit N and left the signature
        ; here; take the unit for every read of this boot (it becomes
        ; BI_UNIT below, which stage 2 and the kernel's root mount
        ; follow) and clear the magic, so a Ctrl-Reset -- the card ROM
        ; always loads unit 1 -- is not chained again.
        lda     BYE_HANDOFF
        cmp     #BYE_HANDOFF_M0
        bne     nohandoff
        lda     BYE_HANDOFF+1
        cmp     #BYE_HANDOFF_M1
        bne     nohandoff
        lda     BYE_HANDOFF_UNIT
        beq     nohandoff
        cmp     #BYE_HANDOFF_MAX+1
        bcs     nohandoff
        sta     params_unit
nohandoff:
        lda     #0
        sta     BYE_HANDOFF
        sta     BYE_HANDOFF+1
        ; the slot, from X (ProDOS boot convention), else $43
        txa
        and     #$8F
        bne     from43
        txa
        bne     have_slot
from43: lda     $43
have_slot:
        and     #$70
        sta     slot16
        beq     no_smartport
        lsr
        lsr
        lsr
        lsr
        sta     slot
        ora     #$C0
        sta     page
        ldx     #$FF
        txs
        ; a SmartPort: $Cn01=$20 $Cn03=$00 $Cn05=$03 $Cn07=$00
        sta     ptr+1
        lda     #0
        sta     ptr
        ldy     #1
        lda     (ptr),y
        cmp     #$20
        bne     no_smartport
        ldy     #3
        lda     (ptr),y
        bne     no_smartport
        ldy     #5
        lda     (ptr),y
        cmp     #$03
        bne     no_smartport
        ldy     #7
        lda     (ptr),y
        beq     is_smartport
no_smartport:
        ldx     #msg_sp - msgs
        jmp     fail
is_smartport:
        ; block driver at $Cn00+($CnFF), SmartPort dispatch three bytes on
        ldy     #$FF
        lda     (ptr),y
        sta     blk_entry
        clc
        adc     #3
        sta     sp_vec
        lda     page
        sta     blk_entry+1
        adc     #0
        sta     sp_vec+1

        ; up to three runs of sectors, from the table the builder filled
        lda     #0
        sta     extent
next_extent:
        ldx     extent
        lda     s2_extents+3,x  ; sectors in this run; 0 ends the table
        beq     loaded_all
        sta     count
        clc
        adc     total
        sta     total
        cmp     #MAXSECT+1
        bcs     no_stage2
        lda     s2_extents,x
        sta     params_blk
        lda     s2_extents+1,x
        sta     params_blk+1
        lda     s2_extents+2,x
        sta     params_blk+2
load:
        jsr     sp_go
        .byte   $01             ; ReadBlock
        .word   params
        bcs     read_error
        inc     params_blk
        bne     next_buf
        inc     params_blk+1
        bne     next_buf
        inc     params_blk+2
next_buf:
        inc     params_buf+1
        inc     params_buf+1
        dec     count
        bne     load
        lda     extent
        clc
        adc     #4
        sta     extent
        cmp     #12
        bne     next_extent
loaded_all:
        lda     total
        bne     check_magic
no_stage2:
        ldx     #msg_s2 - msgs
        jmp     fail
read_error:
        ldx     #msg_rd - msgs
        jmp     fail
check_magic:

        cld
        sei
        ldx     #3
check:  lda     STAGE2,x
        cmp     magic,x
        bne     no_stage2
        dex
        bpl     check

        lda     slot
        sta     BOOTINFO+10     ; BI_SLOT
        lda     params_unit
        sta     BOOTINFO+11     ; BI_UNIT
        lda     sp_vec
        sta     BOOTINFO+12     ; BI_SP_ENTRY
        lda     sp_vec+1
        sta     BOOTINFO+13
        lda     blk_entry
        sta     BOOTINFO+14     ; BI_BLK_ENTRY
        lda     blk_entry+1
        sta     BOOTINFO+15
        lda     #0
        sta     BOOTINFO+16     ; BI_FS_START: the volume is the file system
        sta     BOOTINFO+17
        sta     BOOTINFO+18
        ldx     slot16
        jmp     STAGE2_RUN

sp_go:  jmp     (sp_vec)

fail:
        ldy     #0
        sty     $C000           ; 80STORE off
        sty     $C00C           ; 40 columns
        sty     $C054           ; page 1
        sty     $C051           ; text
say:    lda     msgs,x
        beq     stop
        ora     #$80
        sta     SCRLINE,y
        inx
        iny
        bne     say
stop:   jmp     stop

msgs:
msg_sp: .asciz  "A2BOOT: NOT A SMARTPORT"
msg_s2: .asciz  "A2BOOT: NO STAGE 2"
msg_rd: .asciz  "A2BOOT: READ ERROR"
magic:  .byte   'A', '2', 'S', '2'

params:
        .byte   3               ; parameter count
params_unit:
        .byte   1               ; the boot volume is unit 1
params_buf:
        .word   STAGE2
params_blk:
        .byte   0, 0, 0

slot16: .byte   0
slot:   .byte   0
page:   .byte   0
sp_vec: .word   0
blk_entry:
        .word   0

extent: .byte   0
count:  .byte   0
total:  .byte   0

; the image builder finds this by its mark and fills it in: where the
; sectors of /boot/a2boot are, as three runs of 24-bit start and length
        .ascii  "S2@"
s2_extents:
        .zero   12

        .globl  stage1_end
stage1_end:
