; rwmain.inc -- Main-context RamWorks bank copies and the boot-only alias
; check, built on maux's page-1 COPYIN/COPYOUT (os/maux/vfs/rwmain_asm.s,
; A2-568). Replaces the A2-559 LC-resident blkcache_asm.s: no Language
; Card bytes; every RAMRD/RAMWRT flip happens inside COPYIN/COPYOUT.
;
;   rw_copy_to_bank    in: A=bank, rw_aux, rw_main, rw_len (1..1024)
;   rw_copy_from_bank  in: A=bank, rw_aux, rw_main, rw_len
;   rw_mbox_in         copies Main $BF10-$BF1F -> bank 59 $B7F0
;   rw_mbox_out        copies bank 59 $B7F0 -> Main $BF10-$BF1F
;   rw_alias_check     (segment RWBOOT) in: rw_lo, rw_hi; out C=0 distinct,
;                      C=1 A=bank X=partner it aliases (or A=RWE_*)
;   out: C=0 ok | C=1 A=RWE_*. A, X, Y, N/Z/V clobbered; I, D restored;
;   K_CPY_PROC..K_CPY_ERR ($F7-$FC) saved and restored.
; Preconditions (RWE_STATE): ALTZP=0, RAMRD=0, RAMWRT=0. Windows must lie
; in $0200-$BFFF without wrap (RWE_RANGE); bank < RW_MAX_BANKS (RWE_BANK).
; Interrupts: each RW_CHUNK piece is one SEI ... CLI window (Main mapping
; in the gaps, $C073 = rw_cur_bank, 80STORE/PAGE2 the caller's); the
; caller holds K_NOSWITCH.

.ifndef RWMAIN_INC
RWMAIN_INC = 1

RW_MAX_BANKS = 64
RWE_BANK    = $E1
RWE_STATE   = $E2
RWE_RANGE   = $E3
RWE_LEN     = $E5

        .global rw_copy_to_bank, rw_copy_from_bank, rw_mbox_in, rw_mbox_out
        .global rw_alias_check
        .global rw_aux, rw_main, rw_len, rw_cur_bank, rw_lo, rw_hi

.endif
