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
  continuation cost; `--negative-control` rejects 8 mutated inputs.
- **Gates:** `build/test_proactive_chain` (C model, independent CRC and
  reducer oracle over 4 KiB / 16 KiB same-buffer streams, different
  buffers/tail, and all fail-closed negatives), `make chain-check`
  (`rtl/tb_a2fpga_proactive_chain.v`), `test_a2fpga_proactive_sdk` chain
  + fail-closed cases, and the regenerated RTL golden vectors (now
  including `ARM_CONTINUE`, `TOTAL`/`CAPS2` and multi-reducer readbacks).
  Bare-65C02 guest images use `-ffunction-sections -fdata-sections` and
  `--gc-sections` so adding the new SDK entry points keeps both flat
  images below the GH19 layout gate soft-stack margin.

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
