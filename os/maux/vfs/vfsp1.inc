; vfsp1.inc -- A2-568 no-LC placement: page-1 flip windows, maux copy
; primitives and the VFS trampoline ABI (ca65 side). Keep in sync with
; b59stub.s / b59p1.s (llvm-mos side).
;
; Why page 1: with ALTZP=0, $0100-$01FF is Main RAM no matter what
; RAMRD/RAMWRT say, so code there keeps executing across a mapping flip.
;
; Proposed maux layout (kernel change, see the A2-568 report):
;   $0100-$013E  COPYIN_ENTRY (unchanged: its RAMRD flip redirects fetch)
;   $0140-$0147  P1_VTAB      4 Main-routine vectors (installed at boot)
;   $0148-$0167  P1_MAINCALL  Bank-59 context -> Main routine -> back
;   $0168-$0177  P1_AUXCALL   Main context -> JSR $0200 in Bank 59 -> back
;   $0178-$017F  spare (8 B); kernel stack floor stays at $0180
; COPYOUT_ENTRY moves out of page 1 into the flat image: it only flips
; RAMWRT, and RAMWRT never affects instruction fetch.
;
; P1_MAINCALL  from Bank-59 context (RAMRD=RAMWRT=aux, I=1), X = vector
;              index: flip to Main, interrupt gap (CLI/NOP/SEI), $C073=59,
;              JMP (P1_VTAB,X) as a subroutine, $C073=59, flip back, RTS.
;              A/X/C from the Main routine come back unchanged; Y clobbered.
; P1_AUXCALL   from Main context with $C073 = 59 already: flip to aux,
;              JSR $0200, flip to Main, RTS. A/X/Y/flags pass through.
; The 48 code bytes ship inside the Bank-59 image at BANK59_P1TPL and are
; copied to $0148 at boot with one COPYIN call (vfs_p1_install), so they
; cost no flat bytes; only the 8-byte vector table comes from the flat
; image (it holds flat addresses).

.ifndef VFSP1_INC
VFSP1_INC = 1

P1_BASE      = $0140
P1_VTAB      = P1_BASE           ; 8 B vector table
P1_MAINCALL  = P1_BASE + 8
P1_AUXCALL   = P1_BASE + 8 + 32
P1_CODE      = P1_MAINCALL       ; 48 B of code (MAINCALL + AUXCALL)
P1_CODE_LEN  = 48
P1_LEN       = 56                ; vector table + code

P1X_COPYIN   = 0
P1X_COPYOUT  = 2
P1X_SPREAD   = 4
P1X_SPWRITE  = 6

; maux page-1 copy primitive and the zero-page interface of both
; (entry.frame.equ:11-12, 37-40 in maux-patched 7a1104d)
COPYIN_ENTRY  = $0100   ; aux (K_CPY_PROC) -> Main (K_CPY_MAIN), RAMRD flip
        .global COPYOUT_ENTRY   ; Main -> aux, RAMWRT flip: flat after the move
K_CPY_PROC    = $F7     ; aux pointer (refused if >= $C000)
K_CPY_MAIN    = $F9     ; Main pointer
K_CPY_LEN     = $FB     ; byte count 0..255
K_CPY_ERR     = $FC     ; 0 ok, 1 I/O page, 2 LC page

RW_VFS_BANK   = 59      ; A2-543 carve
RW_CHUNK      = 32      ; bytes per masked window

; Bank-59 fixed ABI (bank59_abi.inc, A2-561) plus the A2-568 addition
BANK59_ENTRY  = $0200
BANK59_P1TPL  = $0208   ; 48 B page-1 code template (new, A2-568)
BANK59_MBOX   = $B7F0
RW_MBOX       = $BF10   ; 16-byte Main mailbox
.ifndef SP_BOUNCE
SP_BOUNCE     = $0800   ; 512 B Main bounce buffer: $0800-$09FF, idle in
.endif                  ; the play image (A2-568 audit); claim it in KBSS

.endif
