# firmware/wpu-fpga — A2FPGA card models, RTL and tests

Executable contracts, synthesizable RTL and matched benchmarks for the
A2FPGA card (bulk-I/O engine, streaming reducer, passive bus tap and the
proactive bus-observed engine, GitHub #18/#19).

| path | what |
|---|---|
| `include/`, `src/` | host models (capture/replay, bulkio, reducer, proactive, SDK) |
| `rtl/` | synthesizable Verilog-2001 + self-checking testbenches |
| `test/` | unit suites, golden-vector generators, A/B benches, harness |
| `Makefile` | `make test`, `test-asan`, `bench`, `rtl-check`, `synth-gowin`, `sdk-emu` |

`make rtl-check` regenerates golden vectors, runs the C-vs-RTL cosim under
iverilog, replays a held-out bus trace to record streaming throughput
(cycles/request, queued cycles, peak FIFO occupancy, drops), lints with
verilator, runs the Yosys generic synthesis stat, compiles both SDK
sources with the pinned LLVM-MOS and executes the SDK guest image in the
vrEmu6502 harness.  `make synth-gowin` maps the
proactive RTL to Gowin GW2AR-18 primitives (**SYNTH-prep**) and, when
`nextpnr-himbaechel-gowin` is installed, place-and-routes the
`proactive_pnr_top` LFSR probe wrapper (A2-3561;
**NON-DEPLOYABLE-PROBE**, never flash) through the min-Fmax gate
(`check-gowin-timing.py`, budget 54 MHz, seed 1; SKIP with the explicit
reason when no nextpnr/Gowin timing tool is installed — `yosys sta`
needs a liberty file).  The standalone proactive top itself cannot be
placed (unconstrained IO), which is why the timing leg uses the probe
wrapper, following `tap_pnr_top`/`coproc_pnr_top`.  A2N20v2 classic free budget (A2-1862): 12,176 LUT / 11,523
FF / 6 BSRAM.  `make synth-gowin` now **fails** when the mapped LUT1-4 or
DFF exceed 25%/15% of that free budget (MUX2_LUT5-8 reported separately).

**RTL sizing rule (A2-1874/A2-1881):** a flat N-bit register with a
one-hot set (`bit[idx] <= 1`) costs an N-way write decode — ~2,800 LUTs
at N=256 — while byte-addressable memory with a one-hot byte write costs
tens; prefer the latter for wide bitmaps.

## A2-1911 sequential publication contract

The proactive engine's original contract accepted any in-range observed
write into the FIFO and advanced the CRC in observation order, so a
`READY` query was reported as the CRC of the *write-event stream* — not
in general the CRC of the final buffer contents (peer review on GitHub
#19).  It now enforces a narrow **sequential publication contract** in
the C model, the RTL, the portable SDK and the bare-65C02 guest path:

- exactly one observed write at each consecutive expected address
  (`base`..`base+len-1`) in that order, no write after the window is
  complete (sticky `ERR_SEQ` / `ERR_OVER` on any deviation);
- the bank/ownership identity (BANK register, `$C0CC-$C0CF`, default 0 =
pinned main RAM) is latched at ARM and any **signalled** switch while
  armed invalidates (`ERR_BANK`) — a 16-bit address can never identify a
  RamWorks/Aux bank, and an unknown bank is refused at ARM.  Only
  signalled switches are visible: the integrator must wire `BANK` to the
  real bank state, or the guest must call `a2fpga_proactive_bank()` on
  every softswitch bank change; an unsignalled switch is invisible
  (unsupported discipline, pinned by the P5b test);
- a complete publication freezes the snapshot (LATCH register,
  `WRITTEN`/len, `STATUS.READY`); the SDK re-reads STATUS/GEN/WRITTEN/
  MOVED/**EPOCH** **before and after** the multi-byte CRC+dirty burst, so
  any mutation, re-arm (EPOCH increments on every ARM, so a raw re-arm
  reusing GEN is still caught) or bank switch interleaving the readback
  falls back to software;
- the software fallback computes the CRC of the final memory with the
  seed latched at ARM, so callers never observe a wrong digest.

Gates: `build/test_proactive_seq` (red-first C model suite),
`rtl/tb_a2fpga_proactive_seq.v` (the same scenarios against the RTL),
the SDK `test_seq_negatives` and the guest negative battery in
`test/proactive_sdk_guest.c` (`$0318` bitmap, checked by `make sdk-emu`).
SYNTH-prep overhead: LUT1-4 2468→2727 (+2.1% of the A2N20v2 free
budget), DFF 953→1008, **BSRAM 0**.

## A2-3586 multi-reducer zero-copy advance

The same drain step that updates CRC32 now also accumulates byte sum,
byte XOR, `$0A` count (wc line count), `$00` count and high-bit count
(registers `$4C-$5C`). The bytes were already observed on the bus for
the CPU's own stores, so the guest pays no per-byte cost: only ARM
setup, polling and the guarded readback. The accumulators share the
CRC's READY contract exactly — a hole, post-commit overwrite or bank
switch invalidates them and `a2f_pro_query_reducers()` copies nothing.
Gates: `build/test_proactive_multired` (C model, host-oracle patterns
at 1 B..16 KiB plus invalidation negatives), `make multired-check`
(RTL bench), and `test/bench_zero_copy_cycles.py` (A2-3593: a real
ratchet gate, not a print-only estimate — it derives the zero-copy
fixed cost by parsing the header register map and counting
`sdk_wreg`/`sdk_rreg` accesses in the SDK ARM and guarded-query
routines, fails if the derived cost exceeds its ratchet or the
feature registers disappear, and its `--negative-control` mode
proves each mutation is rejected; native/framed anchors are the
measured A2-3558 values). Derived fixed cost: 79 accesses × 18
cycles = 1,422 cycles (ARM 18 + query 37 + multi-reducer 22 +
poll 2), break-even vs native CRC-32 at 28 bytes.
GW2A SYNTH-prep delta vs the pre-A2-3586 proactive top: LUT1-4
2131→2634 (+503, 21.6% of the 12,176 free budget), DFF 1043→1179
(+136, 10.2% of 11,523), **BSRAM 0**.

## A2-3689 chained multi-window continuation (512 B filesystem blocks)

The proactive engine now supports chained passive observation for the real
Wozix `read(fd, buf, 512)` pattern, where the 65C02 refills the same
512-byte RAM buffer once per disk block.  `CTRL.ARM_CONTINUE` (`$04`) is
advertised by `CAPS2.CHAIN` (`$61`, bit 0, `A2F_PRO_CAP2_CHAIN`):

- **`ARM`** remains the chain start: clears CRC-32 to `0xFFFFFFFF`, all
  multi-reducers and the new 32-bit cumulative byte count (`TOTAL0..3`,
  `$5D-$60`), latches `BASE/LEN/GEN/IDTAG/BANK`, `EPOCH++`.
- **`ARM_CONTINUE`** succeeds only after a cleanly committed, fully
  drained window (`ARMED=1`, `VALID=1`, `LATCH=1`, no fault bits,
  matching live `BANK`/`IDTAG`, unchanged `GEN`).  It carries the pre-XOR
  CRC state, SUM/XOR/NL/ZERO/HI accumulators and `TOTAL`, re-latches the
  staged `[base, base+len-1]` (same or different RAM buffer, variable
  tail `<512 B`), resets per-window dirty/WRITTEN/MOVED/counters, starts
  at offset 0 and increments `EPOCH`.  While a clean committed snapshot
  is readable (`LATCH=1`), staging new `BASE/LEN` does not fault and does
  not disturb the frozen snapshot until `ARM_CONTINUE` is written.
- **Fail-closed:** continuation from idle/disarmed, an incomplete
  window, any `ERR_SEQ`/`ERR_OVER`/`ERR_BANK`/`ERR_OVERFLOW` fault,
  bank/IDTAG mismatch, a live `GEN` change (`ERR_MOVED`/STALE), or an
  invalid next window (`ERR_LEN`/`ERR_RANGE`) is refused with `ERR_CONT`
  (`$08`), clears `VALID`/`LATCH` and leaves the prior snapshot
  untrustworthy; callers must fresh-`ARM` or recompute in software.
- **SDK:** `a2fpga_proactive_arm_continue(s, base, len)` stages and
  continues (checking `EPOCH++`, `LATCH==0`, `ARMED|VALID`, no `ERR`),
  and `a2f_pro_sdk_total(s, &total)` reads the cumulative chain byte
  count.  Once a continuation is requested, `a2fpga_proactive_snapshot()`
  fails closed with `A2F_PRO_SDK_INVALID` on any hardware refusal rather
  than returning the wrong single-block fallback digest.
- **Zero-copy cost:** `test/bench_zero_copy_cycles.py` derives ARM 18 +
  each `ARM_CONTINUE` 26 accesses (468 cyc/512 B block, counted
  conservatively including its failure-path DISARM guard) + final guarded
  readback/multi-reducer/TOTAL 66 accesses.  Streamed as 512 B blocks:
  4 KiB = 266 accesses = 4,788 cycles (native 215,450; FIFO 11–14 cyc/B
  = 45,056–57,344), 16 KiB = 890 accesses = 16,020 cycles (native
  861,798; FIFO 180,224–229,376).  The A2-3593 single-window ratchet
  (1,422 cycles) is unchanged and new chain ratchets guard the derived
  continuation cost; `--negative-control` rejects mutated inputs (8 original A2-3689 cases
  plus 3 A2-3786 production wc-crc guard/finish mutations).
- **Gates:** `build/test_proactive_chain` (C model, independent CRC and
  reducer oracle over 4 KiB / 16 KiB same-buffer streams, different
  buffers/tail, and all fail-closed negatives), `make chain-check`
  (`rtl/tb_a2fpga_proactive_chain.v`), `test_a2fpga_proactive_sdk` chain
  + fail-closed cases, and the regenerated RTL golden vectors (now
  including `ARM_CONTINUE`, `TOTAL`/`CAPS2` and multi-reducer readbacks).
  Bare-65C02 guest images use `-ffunction-sections -fdata-sections` and
  `--gc-sections` so adding the new SDK entry points keeps both flat
  images below the GH19 layout gate soft-stack margin.

## Chained 512 B-block workload evaluation (A2-3703)

- **Matched workloads:** repeated refills of the same `$4000..$41FF`
  destination buffer for `16 KiB` (`32 x 512 B`), `64 KiB`
  (`128 x 512 B`) and an odd tail `16,447 B` (`32 x 512 B + 63 B`).
  All tiers use the deterministic byte pattern
  `(3 + 11*block + 37*offset) & 0xFF` and verify cumulative CRC-32,
  SUM/XOR/NL/ZERO/HI reducers, 32-bit `TOTAL`, `EPOCH`, `WRITTEN` and
  dirty bitmap against an independent oracle.
- **C model + portable SDK:** `build/test_chained_workload`
  (`test/test_a2fpga_chained_workload.c`) checks every block checkpoint
  for all three workloads, signalled bank switches mid-block and
  between blocks (`ERR_BANK`, then `ERR_CONT` after restoring Bank 0,
  no stale digest; fresh `ARM` recovers), hole/reorder/duplicate/
  post-commit overwrite/FIFO overflow (`ERR_SEQ`/`ERR_OVER`/`ERR_FIFO`,
  `ARM_CONTINUE` refused, `a2fpga_proactive_snapshot()` returns
  `A2F_PRO_SDK_INVALID` with zeroed CRC/dirty/via), and pins the
  unsupported **unsignalled** bank-switch hazard.
- **HOST RTL cosim:** `rtl/tb_a2fpga_proactive_chained_workload.v`
  reproduces all three workloads window-by-window in `iverilog`
  (`32098ca3` / `2d5a08d3` / `8b8b11d6` cumulative CRC-32, matching
  the C and EMU tiers) plus the bank/coherence fail-closed negatives and
  a fresh-ARM recovery check.
- **EMU 65C02 baselines + SDK guest:** `test/bench_chained_cpu.c`
  measures hand-assembled null-fill and fill+table-CRC routines on
  vendored vrEmu6502; `test/chained_workload_guest.c` + runner execute
  the real LLVM-MOS SDK guest for the clean chains, fill-only matched
  baselines, five fail-closed negative modes, and a 64-window micro pair
  measuring the per-`ARM_CONTINUE` call cost.  The guest image links at
  `$1000` with `__stack=0x3FEF` (checked by `check_gh19_layout.py`).
- **Gate:** `make chained-workload-check` runs the C model, CPU bench,
  guest EMU runner, RTL testbench and deterministic 4-way report
  (`test/chained_workload_report.py`, cross-referencing the PHYSICAL
  a2e0 Slot-1 WPU `412f79da` receipt and the HOST-derived zero-copy
  budget).  `make test`/`make test-asan` include the C model, CPU bench
  and ASan model; `make rtl-check` runs the full workload gate.
- **Measured findings (EMU/HOST, not PHYSICAL A2FPGA):** passive snoop
  adds 0 per-byte copy cycles and the model drains one engine tick per
  observed write hidden under the CPU store loop (engine ticks == bytes).
  HOST-derived control is `26 x 18 = 468 cyc/512 B` block plus 66-access
  readback (`16,020` cycles at 16 KiB, `60,948` at 64 KiB): ~92.4–92.5%
  below the PHYSICAL Slot-1 WPU 512 B streaming cost (~12.3–12.8 cyc/B),
  with break-even at one block.  The current LLVM-MOS SDK guest pays
  `5,432 cyc/ARM_CONTINUE` (11.6x the HOST 18-cyc/access estimate due to
  indirect `a2f_sdk_io_t` callbacks and helper frames), so its matched
  chain overhead is 11.35–12.53 cyc/B: ~2.2% below WPU at 16 KiB and
  ~7.9% at 64 KiB, with ~18 KiB break-even.  Inlining the side-port
  transport in the continuation hot path is the obvious next optimization.
- **Bank-identity Trusted boundary:** the engine sees only 16-bit bus
  addresses; `BANK`/`a2fpga_proactive_bank()` signalling is trusted.  A
  RamWorks/Aux switch not signalled to the engine is indistinguishable
  from the pinned bank (pinned in C and RTL tests).  Multi-bank Wozix use
  therefore needs a hardware bank tap or an OS/kernel hook that signals
  every `RAMRD`/`RAMWRT`/BANKSEL change before enabling passive snooping.

## Production FS-buffer `wc -l` + `CRC-32` passive snoop (A2-3771/A2-3786)

The sequential FS read-buffer snoop session (`include/a2fpga_proactive_fs.h`)
turns the A2-3689 chained passive engine into production `wc -l` + `CRC-32`
computation while the existing 512 B FS buffer writes occur:

- **Ownership + generation:** every session names a non-zero 16-bit owner
  token and non-zero generation byte; `IDTAG` is derived from both and
  latched by the card. `continue`/`finish` from another owner/generation
  abort (`DISARM`) the card fail-closed; a reused owner with a new
  generation cannot inherit or finish the old session. The session's
  `A2F_PRO_FS_ERR_OWNER`/`ERR_GEN` outputs are zeroed and sticky-failed.
- **Bank identity + coherence:** the session pins an explicit non-`UNKNOWN`
  `A2F_PRO_BANK_*` value and programs it before ARM; a signalled bank change
  during the session (`a2f_pro_fs_snoop_bank_hook()` or any SDK bank write)
  invalidates (`ERR_BANK`) and disarms. An unsignalled softswitch bank change
  remains the documented Trusted hardware boundary (the engine sees only
  16-bit addresses; the kernel must wire/signal every `RAMRD`/`RAMWRT`/
  `BANKSEL` change).
- **Coherence + invalidation:** the hardware `SEQ` contract rejects holes,
  reorders, duplicates, post-commit overwrites, incomplete windows and FIFO
  overflow. `a2fpga_proactive_query_wc_crc()` reads CRC32, raw `$0A` count
  (`NL0..3`, `wc -l`), cumulative `TOTAL0..3` and optional dirty bytes under
  a before/after guard snapshot of `STATUS` plus the contiguous
  `GEN_LAT..EPOCH` descriptor burst and `MOVED0..3`. Any interleaved store,
  re-arm (`EPOCH`), generation/IDTAG change, bank switch, overflow or fault
  zeroes every output and returns `A2F_PRO_SDK_INVALID`. Production finish
  charges 59 portable side-port accesses (61 with the 512 B dirty byte)
  including page select and `DISARM`; the host suite asserts both counts.
- **IRQ safety:** `a2f_pro_fs_snoop_set_irq_guard()` installs optional
  `lock`/`unlock` callbacks bracketing every card-register sequence (never
  the FS buffer fills). The bare-65C02 production guest uses `SEI`/`CLI`
  around those sequences; the EMU runner injects a real 65C02 IRQ during a
  fill. A benign ISR scratch store outside the armed window preserves the
  exact hardware result; an ISR in-window store triggers the sticky `SEQ`/
  `OVER` fault and `finish_wc_crc()` returns `ERR_FALLBACK` with a zeroed
  result (no stale digest). The host suite also injects window, bank,
  generation and re-arm mutations during the multi-byte retrieval burst.
- **Fail-closed SW fallback:** `a2f_pro_fs_snoop_begin_ex(..., allow_sw=1)`
  enters `sw_mode` when the card is absent, `WOZIX_NO_OFFLOAD=1` /
  `WOZIX_OFFLOAD=0` hides it, or the initial ARM is refused. Every window is
  streamed through `a2f_pro_fs_snoop_observe()` (a no-op on the hardware
  path); `finish_wc_crc()` returns the identical CRC32/raw-`$0A` count with
  `via_hw=0` and a conservative final-window dirty bitmap. Any mid-chain
  hardware fault returns `A2F_PRO_FS_ERR_FALLBACK` with zeroed output so the
  caller reruns the same source in the software path.
- **Gates:** `make test` runs `build/test_proactive_wc_crc` (host oracle,
  ownership/generation/bank/invalidation/IRQ/SW-fallback cases) and
  `make rtl-check` runs `make wc-crc-check` (production guest layout gate,
  EMU `hw`/`sw`/`absent`/`irq`/`irq-bad` modes, native baseline and
  `test/wc_crc_report.py`). The guest image links at `$1000` with
  `__stack=0x3FEF` and `--gc-sections` to stay under the GH19 layout gate.
- **Measured EMU net CPU savings (including setup/retrieval):** matched
  same-fill workloads (512 B refills; independent host streaming oracle):
  `4 KiB` native table CRC+NL compute `262,484` cycles vs passive spend
  `38,490` CPU / `42,586` incl. engine ticks -> net **223,994** CPU
  (`219,898` wall-conservative) cycles eliminated; `16 KiB` `1,049,684` vs
  `94,914`/`111,298` -> net **954,770** (`938,386`) cycles; `64 KiB`
  `4,198,489` vs `320,610`/`386,146` -> net **3,877,879** (`3,812,343`)
  cycles; odd `16,447 B` tail -> net **956,800** (`940,353`) cycles.
  End-to-end totals with the C guest fill (slower codegen than the hand
  baseline fill) still beat the hand baseline by `96,338` / `445,298` /
  `1,841,143` / `445,068` cycles at 4 KiB / 16 KiB / 64 KiB / 16,447 B.
- **Preserved card functions:** no RTL, HDMI or Mockingboard source changed;
  active target stays `a2fpga_proactive` with the existing RTL/cosim/synth
  gates (`make coproc-check`, `make synth-gowin`) unchanged.

## Speculative bounded newline-offset index (gh#52, A2-3802)

- **Contract:** the proactive engine captures up to 16 `$0A` offsets
  (9-bit, relative to the armed window base) while draining the same
  observed writes that feed CRC/sum/xor/reducers.  No second CPU feed:
  `CAPS` adds `LINE_INDEX` (bit 7, default `8'hFF`), `LINE_CAPS=0x62`
  reports `0x41` (version 1, 16 entries), and `LINE_FLAGS=0x63`
  reports `OVERFLOW|UNSUPPORTED|COMPLETE`.  A 20-byte auto-increment
  burst of `LINE_FLAGS..LINE_HI1` returns the whole bounded index.
- **Fail-closed semantics:** `LINE_COUNT`/`LINE_LO0..15`/`LINE_HI0..1`
  read as zero unless the publication is complete, fault-free and
  supported.  Any ARM, successful ARM_CONTINUE, DISARM, continuation
  refusal, sticky fault (stale GEN/ID, bank, gap, overwrite, FIFO) or
  reset clears/masks the index.  `len > 512` reports UNSUPPORTED;
  more than 16 newlines reports OVERFLOW with **no** offsets exposed,
  while the exact 32-bit `NL0..3` count reducer remains valid.  Callers
  use `a2f_pro_fs_snoop_line_index()` and fall back to
  `a2f_pro_fs_line_scan()` (clean software rescan) for OVERFLOW,
  UNSUPPORTED or non-ready windows; partial windows never return an
  index.
- **SDK readback:** `a2f_pro_sdk_line_index()` checks `CAPS` bit 7
  and `LINE_CAPS`, brackets the 20-byte burst with two 15-access guards
  (STATUS + GEN_LAT..EPOCH, checking sticky faults first, then
  ARMED/VALID/BUSY, armed-session GEN/ID/bank and WRITTEN/LATCH/EPOCH)
  and zeroes the output on any interleaving/mismatch.  A pre-gh#52
  bitstream with `CAPS=0x7F` (and no `LINE_CAPS`, read as 0) returns
  `A2F_PRO_SDK_LINE_UNSUPPORTED` instead of `IO`, so the FS layer falls
  back to software rescan without aborting a live HW session.  The FS
  snoop brackets the entire SDK line-index transaction in its IRQ
  guard lock/unlock callbacks (an IRQ during the burst can no longer
  corrupt `EXT_IDX` and still pass the guard).  Measured HOST callback
  cost: **56 accesses** for line index (48 reads, 8 writes), **36
  accesses** for `a2f_pro_sdk_newline_count()` (30 reads, 6 writes).
  FS telemetry tracks `line_hits`, `line_overflows`,
  `line_unsupported`, `offsets_returned` and `line_slots_unused`.
- **Gates:** `build/test_proactive_line_index` (1125 checks, plain +
  ASan/UBSan) covers positive/binary/dense/unsupported/partial windows,
  faults/reset/continue/DISARM, IRQ-guard lock/unlock balance on hit,
  fallback and error paths, legacy `CAPS=0x7F` fallback, and
  owner/gen/bank/sticky-fault fail-closed SDK/FS paths;
  `rtl/tb_a2fpga_proactive_line_index.v` pins the same scenarios plus
  commit-edge prefetch forwarding in iverilog; golden vectors now include
  line registers in every readout and four line-index cases (43 cases /
  52,716 stimuli, 0 failures).
- **Measured HOST benchmark** (`build/bench_line_index`, 65C02
  vrEmu6502, 56-access line query / 36-access count query): on the
  target 512 B buffer line lookup is **455 cyc** vs **19,390 cyc** for a
  software offset rescan and **299 cyc** for the existing count reducer
  (156-cycle index premium); valid hits 6/8 cases, 2 clean fallbacks
  (dense overflow, >512 B unsupported), 104 unused slots, 48 offset bytes
  returned across the table. Every valid hit is cheaper than rescanning;
  net savings over the table are **+67,744 cycles** (fallback rows count
  the lookup overhead as `-455`, not a phantom rescan saving; callers
  still gate on `COMPLETE` and rescan on fallback).

## Freestanding LLVM-MOS bare-65C02 harness recipe (A2-1868/A2-1874)

Some SDK work must run as *real 65C02 object code* inside the vrEmu6502
`//e-lite` harness (the `test/bench_harness.h` bus, RAM and device hooks)
rather than through hand-assembled drivers.  The pieces:

1. **Compile for the bare target** with the pinned toolchain, no LTO so
   the linker sees plain objects:
   `mos-maux-clang -Oz -fno-lto -ffreestanding -nostdlib -Iinclude -c`.
2. **Startup + runtime** (`test/proactive_sdk_start.s`,
   `test/proactive_sdk_rt.s`): `_start` is `sei/cld/ldx #$FD/txs/lda
   #<__stack/sta __rc0/lda #>__stack/sta __rc1/jsr run/jmp self`.  A
   bare image has no crt0, so **it must initialize the soft-stack
   pointer itself** (A2-1893: an uninitialized rc0/rc1 kept
   frame-adjusted RAM residue, which for a long replay landed inside
   the device window and corrupted the observed stream).  Do *not*
   `jsr __do_init_stack`: `libinit-stack.a` provides it only as the
   8-byte RTS-less init fragment the LLVM-MOS crt inlines, so a direct
   call falls through into `.noinit`.  The compiler's library calls
   need the LLVM-MOS runtime: link
   `mos-platform/common/lib/libinit-stack.a` and `libcrt.a`
   (`__ashlqi3`/`__lshr*`), plus
   `lib/clang/24/lib/mos-unknown-unknown/libclang_rt.builtins.a`; provide
   `__memset`/`__memcpy` with the **libcall ABI** (value in A, count in
   X low + `rc4` high, dst `rc2/3`) — the exact encodings are in
   `proactive_sdk_rt.s`, copied from a working maux binary.
3. **Link flat at a known address**: `ld.lld --image-base=0 -Ttext=0x1000
   --defsym=__stack=0x2FEF --defsym=__rc0..31=0..31 ...` (the `__rcN`
   imaginary registers live in zero page; A2-1893 keeps the stack and
   image strictly below the device windows).
4. **Extract the load image**: `test/extract_flat_elf.py ELF --vaddr
   0x1000 --out IMAGE` writes every PT_LOAD byte and prints the halt
   symbol address (the extractor must merge all segments: the halt/init
   sections live in separate PT_LOADs).
5. **Run it** from a small harness runner (e.g.
   `test/test_proactive_sdk_emu.c`): `mem_init()` with the device under
   test, copy the image at `$1000`, `vrEmu6502SetPC(0x1000)`, tick (the
   `vrEmu6502Tick` core advances one *cycle*, so detect the `JMP self`
   park structurally, not by unchanged PC) while ticking a busy device.
6. Guest results go to fixed cells (`$0300..`), which the runner reads
   from `B.main_ram`; `make sdk-emu` runs both the model-card and
   open-bus modes.

The same recipe was used for the A2-1868 proactive SDK image (card path
`crc=78825239 via_hw=1`, open-bus path fail-closed `via_hw=0`).
