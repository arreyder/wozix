# Direct kernel banked-call ABI

Applies to the direct build with kernel patches 0014 (LSEG2) and 0015 (socket descriptors).
Use the generated MAUXPLAY.SYSTEM_Output.txt, direct.map and loaded bytes
together.

## Bank naming: Apple hardware vs the kernel symbols

The kernel's older symbolic bank numbers are **reversed** relative to Apple
hardware (maux's `docs/KSEG.md` F2 documents the same inversion). Read every
bank claim against this table:

| Apple hardware | Softswitch | RDLCBNK2 ($C011) bit 7 | Kernel symbol | Direct-build contents |
|---|---|---|---|---|
| **Bank 1** | $C08B (read RAM + write enable) | 0 | `LCBANK2_RAM` | **free** ($D000-$DFFF; nothing staged) |
| **Bank 2** | $C083 (read RAM + write enable) | 1 | `LCBANK1_RAM` | LSEG2 $D000-$D3FF, KSEG $D400-$DFFF |

$C082 selects ROM, write-protected, bank 2. The A2-1077 bank-bit probe
(a2emu65) and the A2FPGA IIgs MMU model agree with this table. The direct
steady state selects **Bank 1** (`timer.s` `TMR_OWN_03FE`), and the kernel's
`KSEG_CALL` selects Bank 2 for KSEG/LSEG2; the direct IRQ path never
selects a bank.

**Apple Bank 1 is the direct build's free expansion reserve.** A2-1077
audited it (Phase-0 GO): with 15-byte flat stubs that keep the current
symbol addresses, **≈2,387 B** of cold flat code (dead `procdev`/`procbye`
plus `procfork`/`procpool`/`procsig2`/`procmli2`/`PSTAT`/`procsig`) is
net-reclaimable. The prerequisites are an a2boot stage-2 Bank-1 load
record (A2K1 has no `lcb1:` record today) and a `B1_CALL` byte gate; the
audit summary is in the [optimization playbook](maux-optimization-playbook.md).

## Placement and minimum spare bytes

The default A2-995 direct build uses the A2-982 socket layout. Ends are
exclusive. Floors in scripts/check-banked-kernel-abi.py protect the
current margins. A deliberate spend needs review of both the limit and
the caller's stack and IRQ paths.

| Area | Start | End | Limit | Free / floor |
|---|---|---|---|---:|
| Flat main kernel | $2000 | $A7A9 | PT_HOLD $A7E8 | 63 |
| LSEG, main low RAM | $1300 | $1ABD | $1B00 | 67 |
| LSEG2, LC Bank 2 | $D000 | $D307 | $D400 | 249 |
| KSEG, LC Bank 2 | $D400 | $DFFF | $E000 | 1 |
| __init, transient main | $A800 | $B3FD | $B400 | 3 |
| High kernel ZP | $D0 | $100 | 48 bytes | 3 |

LSEG is ordinary main RAM, callable with JSR/RTS under the main
mapping. It is **not** the other $D000 bank. Hardware Bank 1 has a
distinct $D000–DFFF window. Do not count it as resident main space.
__init copies KSEG from $B400 and LSEG2 from $1B00 into Bank 2 before
reusing staging. Both share $E000–FFFF above the switched window.
Check COPYIN_LC and the driver arena separately with check-lc-map.py.

Kernel high ZP accounts for process scratch $D0–DF, scheduler $E0–EE,
cwd $EF–F1, entry/result/copy cells $F3–FC and reserved $FF. The three
holes are $F2, $FD and $FE. This is a conservative allocation band,
not a guarantee of firmware safety. The gate checks bound symbols and
two-byte ZP operands in the Merlin listing. Audit indexed, indirect,
absolute aliases, firmware and separate linked code before allocating.
$FF belongs to K_LCBANK under the selected process's ALTZP mapping.

## KSEG_CALL

1. Enter from executable resident code with main kernel ZP and stack,
   normal binary arithmetic, I set and LC RAM readable. Emit JSR
   KSEG_CALL followed immediately by a little-endian target word. The
   resume address is five bytes beyond the start of the JSR. Do not
   pass a live pointer in P_TMP/P_TMP2 ($D6/$D7).
2. The trampoline consumes the JSR pair, reads the word through $D6/7,
   patches both operand bytes of its own flat JSR, and pushes resume
   minus one, high then low. It pushes the $C011 sample **after** the
   pair, selects $C083 and calls the target. X and carry reach the
   target intact. A and Y are scratch. No other incoming arithmetic
   flags are arguments. The target starts with five bytes on page one
   relative to the original caller, two more than a simple banked
   return record of three bytes. Budget nested frames independently.
3. LSEG2 executes read-only. Return with RTS or tail-jump only to a
   reviewed routine that returns normally and leaves Bank 2 selected.
   PL_BACK tail-jumps to PCPO_PARM_LEN. The serial helpers are
   SER_HOLD, SER_CMD and SER_TAKE. The socket code calls the descriptor
   and open-file helpers, PRC_SEL_CRBNK and COPYIN_ENTRY. SK_DRV jumps
   through the driver vector at $E0FE only when its high byte is nonzero.
   No SCH_SLEEP, SCH_YIELD,
   RTI, CLI, bank changes or transfers to process exit. Record any
   need to wait and unwind to resident code first. This applies even
   when invoked from a tick. A bounded hardware poll is allowed.
4. The tail pushes A, uses TSX and $0102,X to read the saved bank,
   selects $C08B if the caller used Bank 1, restores A, discards the
   bank with PLY and rebuilds N/Z with ORA #0. A and carry are results,
   X/Y and $D6/7 are clobbered. Treat V as unspecified. Maintain I set
   and D clear. Additional clobbers depend on the callee. Net S delta
   after RTS is zero. Never substitute the return PC for the saved
   bank. A Bank 2 → flat → banked chain can resume at a flat PC with a
   Bank 2 frame underneath.

**IRQ boundary.** KSEG_CALL does not mask IRQs itself. An IRQ between
patching and fetching its JSR can redirect the interrupted call even
when all scratch registers are saved. Keep interrupts masked throughout
production calls. A future preemptible implementation needs private
dispatch state, e.g. stacked target-minus-one with a separate return
continuation, plus per-invocation scratch, saved mapping and interrupt
state, and a proven page-one bound. Saving just $D6/7 is insufficient.

Do not leak the kernel's Bank 2 selection across RTI or a user return.
Restore the actual interrupted mapping for a kernel IRQ and the resumed
process's K_LCBANK for a process return. A process may itself have
selected Bank 2. KRN_EXIT and both IRQ tails select using the incoming
$FF after the ALTZP change. No stack operations between that change
and TXS. Preserve K_CALLER_SP on kernel-context IRQs.

## Bank 59 and page one

The direct MLI bridge saves K_NOSWITCH and holds it across dv_send.
vfs_call requires main ALTZP, RAMRD and RAMWRT, refuses bad state with
A=$F2 and carry set, and saves P before SEI/CLD. It guards 80STORE and
PAGE2, selects RamWorks bank 59 via $C073 and calls $0168. ALTZP stays
main. The page-one stub flips RAMRD/RAMWRT to aux for $0200, then both
back to main. The bank saves $00–1F at $BBD0, uses the linker mailbox
at $BBF0 and a downward software stack at $BC00–BFFF. The caller's
mailbox is main $BF10. Account separately for copy scratch $F7–FC.
vfs_call restores the tracked bank and display mapping, restores I/D
and returns A=error, carry set on failure. X/Y and other flags are
scratch. The outer MLI wrapper restores its own X/Y and switch guard.

No blocking or yielding while Bank 59 owns the frame. Only $0148 may
call back to main through the vectors at $0140. It first returns both
memory switches to main. The $101F gap protects $F7–FC, selects
K_CURBANK and opens CLI/NOP/SEI only there. Reselect 59 after the gap
and after the main routine before flipping to aux. Do not open an IRQ
window in aux code. Preserve a balanced hardware stack throughout.

## Evidence and limits

Run scripts/test-host-scripts.sh with the patched release volume and
a2emu65 installed. test-direct-minix.sh runs the static gate and
check-direct-lseg2.py after building the images. The gate matches the
relocated trampoline and process restore patterns, checks LSEG2 listing
coverage, branch destinations and direct transfers, and inspects the
Bank 59 ELF disassembly against loaded bytes, page-one template, gap
and bank restore. It cannot prove indirect jump destinations, runtime
index values, timing of all callers or arbitrary transitive helper
behavior. Review those when changing any approved edge.

The diagnostic starts S at $FF. The first sampled nested IRQ trace
reached $E5 (26 bytes used, measured as $FF minus lowest S). The
resident stack floor is $80. Page-one vectors and flips occupy
$0140–0177 below it. The boot and workstation simulators also enforce
the $0180 boundary across broader workloads. These observations do
not bound all possible nesting. The diagnostic deliberately enables
IRQs on the last call, but permits nested dispatch only at an
interrupted PC inside LSEG2 with Bank 2 selected. It checks the
original bank in both directions, carry, stack balance, the high ZP
canaries and interrupted scratch against an uninterrupted run. It
does not authorize reentry during the self-modifying sequence.
