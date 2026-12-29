# Direct kernel banked-call ABI

Applies to the direct build with kernel patches 0014 (LSEG2) through
0064 (A2-4266 flat-headroom `bra` reclaim; 0063 A2-4230 KEXT-bank skip;
0061 A2-3860 native `PD_STAT` broker in the Bank-1 island; 0060 A2-3525
quota-aware socket control; 0026 retired).
Use the generated MAUXPLAY.SYSTEM_Output.txt, direct.map and loaded bytes
together. Every budget below is the current measurement on the A2-4266
direct build (`scripts/check-banked-kernel-abi.py`, `check-rc1-doc-drift.py`);
the consolidated ledger is [rc1-memory-map.md](rc1-memory-map.md).

## Bank naming: Apple hardware vs the kernel symbols

The kernel's older symbolic bank numbers are **reversed** relative to Apple
hardware (maux's `docs/KSEG.md` F2 documents the same inversion). Read every
bank claim against this table:

| Apple hardware | Softswitch | RDLCBNK2 ($C011) bit 7 | Kernel symbol | Direct-build contents |
|---|---|---|---|---|
| **Bank 1** | $C08B (read RAM + write enable) | 0 | `LCBANK2_RAM` | `B1_CALL` island $D000-$DA95 (2,710 B loaded, A2-1085/1090 + A2-3860 `PD_STAT` broker; 1,111 instructions); 1,386 B free |
| **Bank 2** | $C083 (read RAM + write enable) | 1 | `LCBANK1_RAM` | LSEG2 $D000-$D3FF, KSEG $D400-$DFFF |

$C082 selects ROM, write-protected, bank 2. The A2-1077 bank-bit probe
(a2emu65) and the A2FPGA IIgs MMU model agree with this table. The direct
steady state selects **Bank 1** (`timer.s` `TMR_OWN_03FE`), and the kernel's
`KSEG_CALL` selects Bank 2 for KSEG/LSEG2; the direct IRQ path never
selects a bank.

**Apple Bank 1 holds the direct build's relocated cold clusters; its
remainder is the expansion reserve.** A2-1077 audited it (Phase-0 GO)
as the reserve for **≈2,387 B** of cold flat code, with 15-byte flat
stubs keeping the current symbol addresses. A2-1085/A2-1090 spent
**2,270 B** of it on the island (the A2K1 `lcb1:` record and the
`B1_CALL` byte gate are landed, not future work); A2-3860's `PD_STAT`
broker adds 430 B and A2-3886's fd high-byte guard adds 10 B (2,710 B
loaded, 1,111 instructions), so **1,386 B remain free** as measured by
`check-banked-kernel-abi.py`. The
audit summary is in the
[optimization playbook](maux-optimization-playbook.md).

## B1_CALL and the Apple bank 1 island (A2-1085, expanded by A2-1090)

Apple bank 1 ($D000-$DFFF, $C08B) holds the direct build's relocated cold
clusters: the A2-1077 T1 `procmli2.s` set (PRC_DUP2_SET, PRC_DUP2,
PRC_FDSTAT), the `procpool.s` code (POOL_INIT/POOL_ADDBANK/POOL_SYSCALL/
POOL_CHK/RANGE/RANGES/RD/WR/CP/GO/STATOP/RELEASE; the POOL_N/BANK/OWNER/T/ST
data stays flat), `procsig2.s` (PRC_SIGNAL, PRC_SIGPEND, PRC_SIG_DSP), the
IRQ-clean `procsig.s` subset (PRC_SIG_TST, PRC_SIG_ZRO, PRC_SIG_INH) and
PRC_PSTAT and the A2-3860 `b1_stat` broker (`PRC_STAT` flat stub), assembled separately at
$D000 (`os/maux/direct/bank1.s` + `bank1.cfg` +
`bank1_pool.inc`/`bank1_sig.inc`/`bank1_pstat.inc`/`bank1_stat.inc`,
2,710 B)
and staged by a2boot's `lcb1:` record (A2K1 v2/v3; v3 only changes the aux
bank bytes): the `has_lc` probe runs first, the loader latches $C08B with
reads, restores $C082 before the next sector read and before the jump, and
refuses an LC record when the probe failed. A version-1 stage 2 rejects the
image, so `/boot/maux.old` rollback stays clean. The kernel reaches the island three ways:

- the `kdisp.s` slots for SYS_DUP2/SYS_FDSTAT/SYS_PSTAT/SYS_SIGNAL/
  SYS_SIGPEND hold the island's fixed vectors ($D003/$D006/$D009/$D00C/
  $D00F). A user process traps with bank 1 already selected (the direct
  steady state) and the direct IRQ path never touches an LC bank, so an
  interrupt inside the island is bank-transparent;
- the register-passing flat entries POOL_INIT, PRC_SIG_TST, PRC_SIG_ZRO,
  PRC_SIG_INH and PRC_SIG_DSP keep their old addresses as 5-byte
  `jmp (cell)` stubs whose cell holds the island vector: the stub preserves
  A/X/Y, so the callers (the boot pool init, PRC_BLCK_RTRY's ERR_INTR
  check, SCH_CREATE's signal-row zero, the spawn/fork inheritance and
  PRC_KILL's disposition read) and their argument ABIs are unchanged.
  `check-bank1-map.py` checks the stub bytes and the cell words;
- flat callers with no argument registers use **`B1_CALL`** (procdev.s),
  the `KSEG_CALL` contract with the bank select swapped: `jsr B1_CALL` +
  `da <island entry>` saves RDLCBNK2, selects $C08B, calls, restores the
  entry bank and returns past the inline pointer (X/Y clobbered, A = the
  callee's return).

`inc/direct.equ` pins the sixteen vectors (B1_DUP2_SET/B1_DUP2/B1_FDSTAT =
$D000/$D003/$D006 through B1_STAT = $D02D, after B1_SIG_DSP = $D01E);
the `PD_STAT` broker validates the 6-byte wire parm block and rejects a
nonzero fd high byte with EBADF, resolves maux fds through the open-file
table for descriptor-backed `fstat()`, enforces the 22-byte reply bounds,
rides the existing `PMLI_ST_CALL` `SYS_STAT` lane, and returns direct POSIX
errno values.
`check-bank1-map.py` checks both ends of that contract, the stubs, the
A2K1 record, the callers and the probe order (with negative controls);
`check-banked-kernel-abi.py` checks B1_CALL's byte sequence, audits the
island (no $C0xx operand, no $DFF0-$DFFF, no IRQ opcodes, every byte
reviewed) and enforces the flat reserve floor. The island must not select
an LC bank of its own; `KSEG_CALL` from it composes because it restores the
bank it found. The IRQ-reachable `procsig.s` helpers (PRC_SIGROW,
PRC_SIGBIT, PRC_SIG_RD, PRC_SIGWRB, PRC_SIG_SND -- reached by the ^C/^Z
tick sweeps) stay flat; PSTAT's `stz BANKSEL` and PRC_SIG_ZRO's
`sta RAMWRTMAIN` become calls to the flat `PCB_BANK0`/`PCB_ANX_OFF`
helpers (sched.s) so no island instruction carries a $C0xx operand.
`check-direct-bank1.py` (a2emu65) drives POOL_INIT, the five stubs and the
PSTAT/SIGNAL/SIGPEND vectors against annex/SIG/PCB state and sweeps
interrupt injection across the expanded entry points (51 of 376 land
inside the island).

## Placement and minimum spare bytes

The default A2-995 direct build uses the A2-982 socket layout. Ends are
exclusive. The Free column is the current headroom at A2-4266 (patch 0063
spends 4 B on the A2-4230 KEXT-bank skip and patch 0064 reclaims 4 B with
same-cycle `bra` branches, leaving the flat endpoint and Bank-59 figures
unchanged from A2-3860);
`scripts/check-banked-kernel-abi.py` enforces the floors (flat 512, LSEG
67, LSEG2 249, KSEG 1, `__init` 3, ZP 3). A deliberate spend needs review
of both the limit and the caller's stack and IRQ paths.

| Area | Start | End | Limit | Free / floor |
|---|---|---|---|---:|
| Flat main kernel | $2000 | `KSEG_LOW` $A3E5 | PT_HOLD $A7E8 | **1027** |
| LSEG, main low RAM | $1300 | $1A64 | $1B00 | 156 |
| LSEG2, LC Bank 2 | $D000 | $D307 | $D400 | 249 |
| KSEG, LC Bank 2 (`kdevblk.s`, `kstmask.s`, `ksockctl.s`) | $D400 | $DFB8 | $E000 | 72 |
| Bank 1 island, LC Bank 1 (A2-1085/1090 + A2-3860) | $D000 | $DA96 | $E000 | 1,386 |
| __init, transient main | $A800 | $B3E2 | $B400 | 29 |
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

A2-4230's A2K version 4 adds a top-relative dedicated kernel extension
RamWorks bank: `banks-4` at 9+ banks (`A2K_KEXT_MIN_BANKS`), published in
main ZP `$55` (`$FF` = none below 9 banks). `PRC_BANKPROBE` skips `$55`
alongside tmpfs `$53` and VFS `$54`, keeping the bank out of the process
free list and pool; `os/maux/direct/kext.s` provides the 6-byte leaf call
gate at `$0200` (`jmp $0203` / `lda #$4B` / `rts`) and is empty of cold
modules in PR1. The `PRC_BANKPROBE` skip adds 4 B (patch 0063); patch
0064's four `jmp`→`bra` substitutions reclaim 4 B at the same 3-cycle
cost, so both plain and `--tmpfs` builds keep the flat endpoint `$A3E5`
with 1,027 B free (above the 1 KiB policy floor).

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
back to main. The bank saves $00–1F at $BCB0, uses the linker mailbox
at $BCD0 and a downward software stack gated to 800 B at $BCE0–BFFF
(top $C000; the fixed page occupies the 224 B below the gate floor). The caller's
mailbox is main $BF10. Account separately for copy scratch $F7–FC.
The linked Bank-59 image ends at `$BBBC` in the merged `--tmpfs` build
(244 B below the fixed page `$BCB0`) and at `$B8FA` in the plain build
(950 B below). A2-3860's native `PD_STAT` (`0xDE`) plus A2-3886's
packed wire reply adds 1,220 B `--tmpfs` / 622 B plain (`b59.bin` 44,486 B
`--tmpfs` / 43,816 B plain; `bulkio.lc` 253 B `--tmpfs` / 240 B plain,
3 B free in its LC page) and moves `pd`'s low byte to `$12` `--tmpfs` / `$50` plain; before
it, A2-3826's 16-bit `vfs_copy` batching window added 29 B on both
variants and moved `pd`'s low byte to `$4E` `--tmpfs` / `$E2` plain
(`b59.bin` 43,266 B / 43,194 B; `bulkio.lc` 253 B / 240 B). The
A2-3816-only endpoints were `$B6DB` / `$B66F` and the previous A2-3697
endpoints were `$B64E` / `$B5DF`.
A2-3697's `PD_GETDENTS` (`0xDC`) accounts for +1927 B /
+1790 B over `$AEC7` / `$AEE1` and moves `pd`'s low byte to `$A4`
`--tmpfs` / `$35` plain. A2-3816 then extends the `pd_zone_src` direct
path to ordinary full 512 B block reads (`tb_want`/`tb_mode` storage,
+138 B loaded image), moving `pd`'s low byte to `$31` `--tmpfs` / `$C5`
plain and saving 18,885 cycles per 512 B block in its guest sim
measurement. Of the earlier changes, `SYS_XUNLINK`'s type check in `pdos.c` adds 64 B / 70 B and
moves `pd`'s low byte to `$21` `--tmpfs` / `$3B` plain; before it, A2-3699 reclaimed 520 B on both variants by compiling out
the host-only cache counters, specializing the 2-slot LRU (patch 0023),
looping `mnt_attach`'s superblock copy and sharing/looping
`mx_zone_slot_dbl` helpers in `b59asm.s`, and pinning the pdos aliases
relative to `pd` in `b59.ld`; the `.bss` pad was trimmed 19 B so
`pd.fs.cache` keeps its pre-reclaim page offset (`pd` low byte `$F5`
plain / `$E1` `--tmpfs`). A2-3727 reclaimed another 771 B on both
variants by scanning `mx_lookup` components in place, narrowing the
writer split/write-span types (patch 0024), and sharing the bank's
`mx_zero`/`mx_copy` helpers for dirent and zero-extend buffers, with the
`.bss` pad trimmed 11 B so `pd.fs.cache` keeps the same page offsets
(2 B plain / 38 B tmpfs); the 8-phase `ls`/`ls -l` cycle check is faster
in all four cases vs A2-3699 (-0.10% to -0.18%) with identical output
and SmartPort counts;
A2-3676 moved the fixed ABI page from `$BBD0-$BBFF` to `$BCB0-$BCDF`
inside the 224 B below the 800 B gate floor (+224 B), changing only the
absolute fixed-page address operands (no instruction-size or BSS-layout
change) and leaving `pd`/`resolved`/`scratch`, cached-zone page offsets
and cycle paths identical;
A2-3624 reclaimed 1,033 B tmpfs / 1,061 B plain, A2-3637's
65C02 `mx_zone_slot_dbl` reclaimed 795 B more on both, and A2-3638 spent
27 B on a `.bss` alignment pad that restores the cached-zone page offsets
and bulk-copy cycle count, for a net +768 B over A2-3624; A2-3648/A2-3649
then aliased the Minix writer path scratch onto the pdos `scratch` and
`resolved` pools on `__mos__` and replaced the 64 B `ref_inode` copy with
a 12 B child metadata cache reusing `node`, while growing that `.bss` pad
so `pd`/`resolved`/`scratch` keep their page offsets; A2-3660 adds
unconditional `drop_paths()`/`commit_path()` invalidation on every path
mutator (including all error returns), patch-0022 `_Static_assert` alias
bounds, and shrinks the per-variant `.bss` pad to 32 B plain / 68 B tmpfs
to offset its +39 B / +3 B text, preserving the same addresses and
headroom);
A2-3646 caps the `b59.ld` ZP region at `$A0-$CF` and asserts `.zp.bss`
ends at or below `$D0`, below kernel high ZP `$D0-$FF`; `asm_test_layout.c`
pins `mx_zone_slot_dbl`'s Minix struct offsets to the generated VFS headers,
and `b59.ld` link ASSERTs plus the build's `llvm-nm` alias check guard the
pool offsets. `scripts/check-rc1-doc-drift.py` checks the live ELF
`__bank59_end` against the ledger.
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
