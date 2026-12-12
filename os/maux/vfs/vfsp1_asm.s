; vfsp1_asm.s -- A2-568 no-LC VFS placement, Main (flat) side:
;   * vfs_p1_install: boot-time install of the page-1 windows. The 48
;     code bytes come from the Bank-59 image (BANK59_P1TPL) with one
;     COPYIN call; only the 8-byte vector table is stored here.
;   * vfs_call: the kernel's downcall into the Bank-59 VFS
;   * up_sp_read / up_sp_write: SmartPort upcall targets that P1_MAINCALL
;     reaches from Bank-59 context
; Interface and constants: vfsp1.inc. Zero Language Card bytes.

        .setcpu "65SC02"
        .include "vfsp1.inc"
        .include "spblk.inc"

        .export vfs_p1_install, up_sp_read, up_sp_write
        .export vfs_cur_bank, sp_vfs_unit, p1_vtab_src

RWBANK     = $C073
CLR80STORE = $C000
SET80STORE = $C001
RDRAMRD    = $C013
RDRAMWRT   = $C014
RDALTZP    = $C016
RD80STORE  = $C018
RDPAGE2    = $C01C
PAGE2OFF   = $C054
PAGE2ON    = $C055

UP_BLK     = $08        ; rc8..rc10: block number from the Bank-59 stub

; ------------------------------------------------------------------
; Boot only (I=1, Main mapping, the Bank-59 image already loaded):
; page-1 code from Bank 59, then the vector table. C=1 if COPYIN refused.
        .segment "VFSBOOT"
vfs_p1_install:
        lda #<BANK59_P1TPL
        sta K_CPY_PROC
        lda #>BANK59_P1TPL
        sta K_CPY_PROC+1
        lda #<P1_CODE
        sta K_CPY_MAIN
        lda #>P1_CODE
        sta K_CPY_MAIN+1
        lda #P1_CODE_LEN
        sta K_CPY_LEN
        lda #RW_VFS_BANK
        sta RWBANK
        jsr COPYIN_ENTRY
        lda vfs_cur_bank
        sta RWBANK
        ldx #7
:       lda p1_vtab_src,x
        sta P1_VTAB,x
        dex
        bpl :-
        lda K_CPY_ERR
        cmp #1                  ; C=1 on a refused copy
        rts

; ------------------------------------------------------------------
        .segment "CODE"
p1_vtab_src:                    ; installed at P1_VTAB ($0140)
        .word COPYIN_ENTRY      ; X=0  aux -> Main
        .word COPYOUT_ENTRY     ; X=2  Main -> aux (flat after the move)
        .word up_sp_read        ; X=4
        .word up_sp_write       ; X=6

; ProDOS-hosted maux inlines the downcall in vfs_req. Omit the unused
; second copy there so the IRQ guard fits the resident window.
.ifndef VFS_INLINE_REQ
        .export vfs_call
; vfs_call: one VFS request. The kernel has filled Main $BF10-$BF1F and
; holds K_NOSWITCH; ALTZP/RAMRD/RAMWRT are Main. The Bank-59 entry copies
; the mailbox in and the reply back out itself (through the stubs) and
; saves/restores $00-$1F. 80STORE is forced off for the whole downcall:
; with it on, $0400-$07FF (and $2000-$3FFF under HIRES) of the Bank-59
; image would follow PAGE2 instead of RAMRD/RAMWRT.
; out: C=1 A=$F2 if refused (state); otherwise C = the translated VFS error
; byte (0 = OK, A = the same byte, ABI section 2). A, X, Y clobbered; I and
; D restored.
vfs_call:
        bit RDALTZP
        bmi @state
        bit RDRAMRD
        bmi @state
        bit RDRAMWRT
        bmi @state
        php
        sei
        cld
        lda #0
        bit RD80STORE
        bpl :+
        ora #$80
        bit RDPAGE2
        bpl :+
        ora #$40
        sta PAGE2OFF            ; memory select only (80STORE on)
:       pha
        sta CLR80STORE          ; (harmless if already off)
        lda #RW_VFS_BANK
        sta RWBANK
        jsr P1_AUXCALL
        sta vfs_err             ; A2-580: keep the translated error byte
        lda vfs_cur_bank
        sta RWBANK
        pla
        bpl :+
        sta SET80STORE
        asl a
        bpl :+
        sta PAGE2ON
:       plp
        lda vfs_err             ; ABI section 2: carry + A = error byte
        cmp #0
        beq :+
        sec
        rts
:       clc
        rts
@state: lda #$F2
        sec
        rts

.endif

; SmartPort upcall targets (P1_MAINCALL X=4/6), Main mapping, I=1.
; Block number in rc8..rc10 ($08-$0A), data in the bounce buffer. The
; firmware runs with interrupts enabled (Main mapping, K_NOSWITCH held).
; out: C/A from the driver.
.ifndef SP_OPEN_IRQ
SP_OPEN_IRQ = 0
.endif
.ifndef SP_MASK_IRQ
SP_MASK_IRQ = 0
.endif
.if SP_OPEN_IRQ || SP_MASK_IRQ
; A2-603 (maux build): sp_go sets the I flag itself across the firmware
; call (cli under SP_OPEN_IRQ, sei under SP_MASK_IRQ; A2-817 switched the
; maux build to SP_MASK_IRQ) and plp restores the caller's I, so these
; tail-call -- no frame of their own.
up_sp_read:
        jsr up_args
        jmp sp_read_blk512
up_sp_write:
        jsr up_args
        jmp sp_write_blk512
.else
up_sp_read:
        jsr up_args
        cli
        jsr sp_read_blk512
        sei
        rts
up_sp_write:
        jsr up_args
        cli
        jsr sp_write_blk512
        sei
        rts
.endif
up_args:
        ldx #2                  ; A2-821: block copy as a loop
:       lda UP_BLK,x            ; (was 3x lda/sta pairs, 7 B shed
        sta sp_blk,x            ; for the sp_go retry in spblk.s)
        dex
        bpl :-
        lda #<SP_BOUNCE
        sta sp_buf
        lda #>SP_BOUNCE
        sta sp_buf+1
        lda sp_vfs_unit
        rts

        .segment "DATA"
vfs_cur_bank: .byte 0           ; integrator: bind to K_CURBANK
vfs_err:      .byte 0           ; last downcall's translated error byte (A2-580)
sp_vfs_unit:  .byte 1           ; SmartPort unit of the Minix root
