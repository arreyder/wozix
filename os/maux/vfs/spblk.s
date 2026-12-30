; spblk.s -- 65C02 SmartPort 512-byte block driver for the M7+ Minix v2
; VFS (A2-550). Interface and preconditions: spblk.inc.
;
; Design notes
; * Discovery follows the Apple IIc/IIgs firmware convention: a slot ROM
;   is a SmartPort when $Cn01=$20, $Cn03=$00, $Cn05=$03 and $Cn07=$00.
;   The SmartPort entry is $Cn00 + ($CnFF) + 3 (the ProDOS block entry
;   is $Cn00 + ($CnFF)). Slot 7 is probed first, then 6..1. Slot 3 is only
;   probed when SLOTC3ROM is on: reading $C3xx with it off sets INTC8ROM
;   and maps the internal 80-column firmware into $C800.
; * The SmartPort call is the standard inline form
;       JSR entry / .byte cmd / .word plist
;   with a 3-parameter list (count=3, unit, buffer, block-or-code). It is
;   executed from a small stub in the DATA segment, so the CODE segment
;   is never written (it may live in write-protected Language Card RAM
;   or ROM-like storage). DATA must be main RAM $0200-$BFFF.
; * Interrupts: by default (SP_MASK_IRQ=0, Agent 0's A2-559 decision and
;   the A2-543 §2.2(a) posture) the firmware runs with the caller's I
;   flag: the driver refuses ALTZP/RAMRD/RAMWRT, so an interrupt during
;   the call sees the Main mapping, and the kernel holds K_NOSWITCH
;   across a zone pair. PHP/PLP still bracket the call (D is cleared for
;   the firmware and restored). Assemble with -D SP_MASK_IRQ=1 to mask
;   interrupts for the firmware call (the original A2-550 rule).
; * No zero page is used by this module. The firmware itself may use
;   zero page per its own contract (the A2-550 MAME run reports it).

        .setcpu "65SC02"
        .include "spblk.inc"

.ifndef SP_MASK_IRQ
SP_MASK_IRQ = 0
.endif
; SP_OPEN_IRQ (A2-603, maux build): sp_go itself opens interrupts for the
; firmware call (cli after its php; its plp restores the caller's I), so
; vfsp1_asm.s's upcall targets can tail-call instead of cli/jsr/sei --
; two bytes less hardware stack under the firmware's own 16.
; A2-817: the maux build now assembles SP_MASK_IRQ=1 instead. An IRQ
; taken inside the SmartPort firmware's inline-parameter dispatch
; returns through the kernel wrapper and the firmware's stacked-frame
; adjust (+3) lands on a foreign frame, corrupting its return into the
; staging routine (mid-instruction $1211 php -> stale-frame rts -> BRK
; at the post-cutover VRES call). Masking across the stub call removes
; the race; vfsp1_asm.s tail-calls under either flag.
.ifndef SP_OPEN_IRQ
SP_OPEN_IRQ = 0
.endif
; A2-622 (A2-613 N-c): the two are opposites (sei vs cli right after php).
.assert !(SP_MASK_IRQ && SP_OPEN_IRQ), error, "SP_MASK_IRQ and SP_OPEN_IRQ are mutually exclusive"

RAMRDOFF     = $C002
RAMWRTOFF    = $C004
SETSLOTCXROM = $C006
SETINTCXROM  = $C007
RDRAMRD      = $C013
RDRAMWRT     = $C014
RDCXROM      = $C015
RDALTZP      = $C016
RDC3ROM      = $C017
RD80STORE    = $C018
RDPAGE2      = $C01C
PAGE2OFF     = $C054
PAGE2ON      = $C055

; sp_find runs once at boot (A2-568: boot-only segment SPBOOT, so the
; resident driver is only the call path below).
        .segment "SPBOOT"

; ------------------------------------------------------------- sp_find
sp_find:
        php
        sei
        lda #0
        bit RDCXROM             ; INTCXROM on? show the slot ROMs
        bpl :+
        sta SETSLOTCXROM
        lda #$80
:       sta fsave
        ldx #7
@slot:  cpx #3
        bne @probe
        bit RDC3ROM             ; slot 3 ROM only if SLOTC3ROM is on
        bpl @next
@probe: txa
        ora #$C0
        sta peek+2              ; peek = LDA $Cn00,Y
        ldy #$01
        jsr peek
        cmp #$20
        bne @next
        ldy #$03
        jsr peek
        bne @next               ; $Cn03 = $00
        ldy #$05
        jsr peek
        cmp #$03
        bne @next
        ldy #$07
        jsr peek
        bne @next               ; $Cn07 = $00: SmartPort
        ldy #$FF
        jsr peek
        clc
        adc #3
        bcs @next               ; entry would leave the slot page
        sta stub+1
        lda peek+2
        sta stub+2
        stx sp_slot
        bra @done
@next:  dex
        bne @slot
        stz sp_slot             ; X=0: none found
@done:  bit fsave
        bpl :+
        sta SETINTCXROM
:       plp
        lda sp_slot
        bne :+
        lda #SPE_NOSP
        sec
        rts
:       clc
        rts

        .segment "CODE"

; ------------------------------------------------------- public calls
sp_status:
        ldy #SP_CMD_STATUS
        bra sp_call_x
sp_read_blk512:
        ldy #SP_CMD_READ
        bra sp_call
sp_write_blk512:
        ldy #SP_CMD_WRITE
        bra sp_call

err_state:
        lda #SPE_STATE
        sec
        rts
err_nosp:
        lda #SPE_NOSP
        sec
        rts
err_buf:
        lda #SPE_BUF
        sec
        rts

; STATUS: the code byte goes where READ/WRITE put the block low byte.
sp_call_x:
        bit RDALTZP             ; state check BEFORE any store: with
        bmi err_state           ; RAMWRT on a store would land in aux
        bit RDRAMRD
        bmi err_state
        bit RDRAMWRT
        bmi err_state
        stx sp_blk
        bra sp_go

; A = unit, Y = command
sp_call:
        bit RDALTZP
        bmi err_state
        bit RDRAMRD
        bmi err_state
        bit RDRAMWRT
        bmi err_state
sp_go:  sta sp_unit
        sty stub+3              ; inline command byte
        lda sp_slot
        beq err_nosp
        ; buffer: $0200 <= buf and buf+$1FF <= $BFFF
        ldx sp_buf+1
        cpx #$02
        bcc err_buf
        lda sp_buf
        beq @aligned
        cpx #$BE                ; unaligned: high byte <= $BD
        bcs err_buf
        bra @bufok
@aligned:
        cpx #$BF                ; aligned: high byte <= $BE
        bcs err_buf
@bufok:
        php
.if SP_MASK_IRQ
        sei
.endif
.if SP_OPEN_IRQ
        cli
.endif
        cld                     ; D=0 for the firmware (A2-622 N-d: see plp)
        lda #0
        bit RDCXROM
        bpl :+
        sta SETSLOTCXROM
        ora #$80
:       bit RD80STORE           ; 80STORE+PAGE2 would send $0400-$07FF
        bpl :+                  ; (firmware screen holes) to aux
        bit RDPAGE2
        bpl :+
        sta PAGE2OFF
        ora #$40
:       sta fsave
        jsr stub                ; -> SmartPort; returns C, A, X/Y
        beq @ok                 ; A2-821: nonzero status = firmware
        jsr stub                ; error; an IRQ in the dispatch-entry
@ok:    sta sp_err              ; window fast-fails $28-class. One
                                ; re-issue: block ops are idempotent
        stx sp_cnt
        sty sp_cnt+1
        ror sp_cflag            ; bit 7 = firmware carry
        bit fsave
        bvc :+
        sta PAGE2ON
:       bit fsave
        bpl :+
        sta SETINTCXROM
:       plp                     ; caller's I; D comes back as the caller's
                                ; D, which is always 0 here: vfs_req's cld
                                ; runs first and every caller has D=0 as a
                                ; precondition (clear, not save/restore)
        ldx sp_cnt
        ldy sp_cnt+1
        lda sp_cflag
        asl a                   ; C = firmware carry
        lda sp_err
        rts


; ------------------------------------------------------------ data
        .segment "DATA"
peek:   lda $C700,y             ; high byte patched by sp_find
        rts
stub:   jsr $C700               ; target patched by sp_find
        .byte SP_CMD_STATUS     ; stub+3: command
        .word plist
        rts
plist:  .byte 3                 ; parameter count
sp_unit:
        .byte 0
sp_buf: .word 0
sp_blk: .byte 0, 0, 0           ; block lo/mid/hi, or status code
sp_slot:
        .byte 0                 ; 0 = sp_find not run / none found
sp_entry = stub+1
sp_err: .byte 0
sp_cnt: .word 0
sp_cflag:
        .byte 0
fsave:  .byte 0
