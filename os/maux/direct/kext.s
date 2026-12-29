; kext.s -- dedicated kernel extension RamWorks bank (A2-4230, Option C PR1).
;
; a2boot v4 stages this image in aux bank banks-4 ($C073) at $0200 on cards
; with at least A2K_KEXT_MIN_BANKS (9) banks.  4..8 bank machines skip the
; optional segment and leave bank banks-4 free as before.  This bank is empty
; of cold modules in PR1: the flat kernel remains at $2000-$5FFF and no
; syscall, IRQ or process path enters here yet.
;
; CALL CONTRACT (for the first users and the a2emu65 trampoline microbench):
;   - enter with I set, D clear, ALTZP main (main stack and zero page), the
;     caller's process map in RAMRD/RAMWRT, and $C073 = banks-4;
;   - call $0200 with JSR; the gate is three bytes so future entries can
;     occupy fixed slots after it without moving $0200;
;   - the stub is a leaf: it opens no interrupt window (no CLI/SEI), touches
;     no softswitch, no zero page, no page-1 data and no I/O.  An IRQ that
;     lands between instructions leaves no partial state behind;
;   - PR1's ping returns A = $4B ('K') and preserves X/Y; LDA sets N/Z.
;     Callers restore RAMRD/RAMWRT and $C073 before returning to main code.
;
; `scripts/check-banked-kernel-abi.py` audits the built image's I/O/IRQ ops
; and `scripts/bench-kext-trampoline.py` measures the round-trip in a2emu65.

.setcpu "65C02"

KEXT_ENTRY = $0200
KEXT_MAGIC = $4B

.segment "KEXT"
kext_gate:
        jmp     kext_ping       ; $0200 fixed call-gate slot (3 bytes)
kext_ping:
        lda     #KEXT_MAGIC     ; $0203: A = 'K', N/Z updated, X/Y untouched
        rts
kext_end:
.assert kext_gate = KEXT_ENTRY, error, "kext call gate must stay at $0200"
.assert kext_end <= $0220, error, "PR1 kext stub grew past its 32-byte slot"
