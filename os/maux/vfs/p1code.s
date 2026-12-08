; p1code.s -- A2-568 page-1 flip windows (48 bytes, run address $0148).
; Built into a raw binary (p1code.cfg) that the Bank-59 image carries at
; BANK59_P1TPL; vfs_p1_install copies it to page 1 at boot. Every byte
; here executes with RAMRD/RAMWRT in either state, which only page 1
; (ALTZP=0) allows. No flat-kernel symbol is referenced: only page-1
; addresses, $0200 and soft switches.

        .setcpu "65SC02"
        .include "vfsp1.inc"

RWBANK    = $C073
RAMRDOFF  = $C002
RAMRDON   = $C003
RAMWRTOFF = $C004
RAMWRTON  = $C005

        .segment "P1CODE"
p1_start:
; From Bank-59 context (RAMRD=RAMWRT=aux, I=1), X = vector index.
p1_maincall:
        sta RAMRDOFF            ; Main mapping (A is not disturbed)
        sta RAMWRTOFF
        cli                     ; interrupt gap: the maux ISR survives
        nop                     ; only the Main mapping, which this is
        sei
        ldy #RW_VFS_BANK        ; a gap interrupt may have moved $C073
        sty RWBANK
        jsr p1_jmp
        ldy #RW_VFS_BANK        ; the Main routine may have opened its
        sty RWBANK              ; own interrupt window
        sta RAMRDON             ; back to Bank 59
        sta RAMWRTON
        rts
p1_jmp: jmp (P1_VTAB,x)
.assert * - p1_start = P1_AUXCALL - P1_MAINCALL, error, "P1_AUXCALL offset"
; From Main context with $C073 = the VFS bank already selected.
p1_auxcall:
        sta RAMRDON
        sta RAMWRTON
        jsr BANK59_ENTRY        ; the pinned Bank-59 vector
        sta RAMRDOFF
        sta RAMWRTOFF
        rts
.assert * - p1_start = P1_CODE_LEN, error, "P1_CODE_LEN out of date"
