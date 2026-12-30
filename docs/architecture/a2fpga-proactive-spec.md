# A2FPGA Proactive Bus-Observed Accelerator — Specification v1.0 (GitHub #19)

Status: **HOST model (`A2-1863`) + synthesizable RTL cosim (`A2-1868`);
no synthesis baseline on real silicon (Yosys generic-cell stat only).**
The register contract below is the executable model
(`firmware/wpu-fpga/include/a2fpga_proactive.h`,
`firmware/wpu-fpga/src/a2fpga_proactive.c`), its unit/fuzz suite
(`test/test_a2fpga_proactive.c`, 198,464 checks) and the 3-way benchmark
(`test/bench_proactive_ab.c`, `test/run_proactive_bench.sh`).

Fabric numbers anywhere in this tree remain **UNVERIFIED ESTIMATES**
(GitHub #18); the cycle grid below is a model contract, not synthesis
evidence.

## 1. Place in the system

The passive sibling of the A2-1656 streaming reducer.  The reducer is
request/response (START → engine reads RAM → poll → read back); the
proactive engine snoops the CPU's own writes into an armed window and
keeps a streaming CRC32 and a 64-byte-granularity dirty bitmap current
*while the CPU publishes the data*, so the result exists before anyone
asks for it.  It shares the card side-port layout at `$C0CC-$C0CF`
(`EXT_IDX`/`EXT_DATA`/`EXT_STAT`) with the reducer; `EXT_IDX` reads
`0x50` so a driver can tell the engines apart.  It includes only
`a2fpga_card.h` and links without either active engine.

## 2. Fail-closed contract

A snoop cannot stall the CPU, so the engine must never silently return
a stale or partial result.  Three caller-programmed invariants are
checked on every observed write and every query:

- **range** — `BASE`/`LEN` inside `$0200-$BFFF`, 1..`0x4000` bytes,
  must not wrap;
- **identity** — `IDTAG`, latched at ARM; reprogramming it invalidates
  (`BADID`) until the next ARM;
- **generation** — `GEN`, latched at ARM; reprogramming it invalidates
  (`STALE`) until the next ARM.  Rewriting `BASE`/`LEN`/`CRC_SEED`
  while armed is the same class of contract change (`STALE` with
  `ERRCODE=MOVED`).

Hardware hazards are explicit: observed writes are queued in a
16-entry snoop FIFO drained one per fabric cycle; a write that arrives
with the queue full is **dropped** (`OVERFLOW`) and the snapshot is
invalidated; a query while the queue is not drained reports `BUSY`.
Any fault clears `STATUS.VALID`; the driver must re-ARM or fall back to
a native pass.  `CTRL.ARM` re-latches the tags and resets the result;
a rejected ARM (zero/oversize length, out-of-window or wrapping range)
leaves the engine unarmed with `STATUS.ERR` and an `ERRCODE`.

## 3. Register file (indexed, 0x00..0x7F)

| idx | name | R/W | meaning |
|---|---|---|---|
| 0x00 | `ID` | RO | 0x50 |
| 0x01 | `VER` | RO | 0x10 |
| 0x02 | `CAPS` | RO | CRC32, DIRTY, TAGS, FIFO, SEED |
| 0x03 | `CTRL` | W | ARM / DISARM |
| 0x04 | `STATUS` | RO | ARMED, VALID, READY, BUSY, OVERFLOW, STALE, BADID, ERR |
| 0x05 | `ERRCODE` | RO | NONE/LEN/RANGE/MOVED |
| 0x06/07 | `BASE_LO/HI` | W | window start |
| 0x08/09 | `LEN_LO/HI` | W | byte count (1..0x4000) |
| 0x0A | `GEN` | W | live generation tag |
| 0x0B | `IDTAG` | W | live identity tag |
| 0x0C..0F | `CRC0..3` | RO | final digest (state ^ 0xFFFFFFFF), LE |
| 0x10..2F | `DIRTY0..31` | RO | 256 bits, bit b = 64-byte block b |
| 0x30..33 | `MOVED` | RO | observed writes consumed (32-bit) |
| 0x34..37 | `DROPS` | RO | dropped writes (saturating) |
| 0x38..3B | `RANGE` | RO | out-of-window writes seen while armed |
| 0x3C..3F | `SEED` | RW | CRC running state before the final xor |
| 0x40 | `GEN_LAT` | RO | latched generation tag |
| 0x41 | `ID_LAT` | RO | latched identity tag |
| 0x42 | `FIFO` | RO | queued observed writes |
| 0x43..46 | `HITS` | RO | in-window writes accepted (32-bit) |

Multi-byte values are little-endian over consecutive indices;
`EXT_IDX` bit 7 auto-increments on each `EXT_DATA` access, so the
driver reads CRC + dirty with one index write plus a burst.

**CRC semantics.** Bytes are processed in *observation order* (the order
the CPU stored them), which equals `crc32(window)` whenever the window
is filled once in ascending order (the normal publish pattern, tested);
out-of-order or overlapping rewrites are well-defined too, and the unit
suite pins them against an independent table-driven oracle.  A
multi-window stream carries the running state through `SEED` exactly
like the reducer's `CRC_SEED`.

## 4. Cycle model (1 cycle = 1 PHI2 at 1.023 MHz)

| item | cycles |
|---|---:|
| `ARM` → live | 12 |
| observed write: enqueue + CRC byte + dirty bit | 1 |
| per query latch | 1 |

The model charges the snoop one fabric cycle per observed write.  The
3-way bench measures its drain in the emulator (`engine_ticks`) and also
proves the headroom: a 65C02 publishes at ~22 cycles/byte (pattern fill
through `STA (zp),Y`), so the 1-cyc/byte snoop is fully hidden behind
the CPU's own stores.

## 5. Measured 3-way A/B (A2-1863, HOST vrEmu6502 + a2emu65)

Workload: publish `stream_byte(i)` (16-byte pattern) to `$4000..`
through real 65C02 stores, then obtain CRC32 + dirty bitmap.  Three
methods, identical data; the native CRC32 image is cross-checked
cycle-for-cycle with `a2emu65` (`--load --pc --halt-pc --profile`).

| n | publish CPU | snoop eng | native CRC pass | offload cpu/eng/wall | proactive arm | query | result ready |
|---:|---:|---:|---:|---:|---:|---:|:--:|
| 256 | 5,686 | 256 | 15,252→15,254 | 224 / 294 / 518 | 107 | 95 | yes |
| 2,048 | 45,306 | 2,048 | 121,078→121,080 | 224 / 2,198 / 2,422 | 107 | 119 | yes |
| 16,384 | 362,266 | 16,384 | 967,686→967,688 | 224 / 17,430 / 17,654 | 107 | 343 | yes |

(`native` shows the shared-runner number → the canonical a2emu65-accounted
number, equal to a2emu65 in-process and out-of-process.)

**Result latency after the CPU's last store** (what the assignment asks:
"when the 65C02 asks for the result, the FPGA already has it"):

| n | native (mask+CRC) | offload (mask+wait) | proactive (query) | vs native | vs offload |
|---:|---:|---:|---:|---:|---:|
| 256 | 15,283 | 547 | **95** | 160.9× | 5.8× |
| 2,048 | 121,152 | 2,494 | **119** | 1,018.1× | 21.0× |
| 16,384 | 968,096 | 18,062 | **343** | 2,822.4× | 52.7× |

ARM is 107 cycles, one-time per armed window (amortized over every
query).  Dirty-bitmap burst cost (native/offload must synthesise it):
29/72/408 cycles; the snooper tracks it at zero CPU cost.  CRC32 parity
`sw == hw == proactive == independent C oracle` at every size
(`34a8f2c9` / `2881bf1d` / `7865cbef`).

**Fallback.**  With the generation bumped after publish the query
reports `INVALID` (0x21: STALE|VALID cleared) at the same O(1) cost,
and the driver recomputes natively: total ≈ native pass + one query —
i.e. fail-closed costs the native path plus a bounded check, never a
wrong result.

## 6. Verification

- `test/test_a2fpga_proactive.c`: **198,464 checks, 0 failures ×2**
  (plain + ASan/UBSan) — CRC known-vector + table-oracle parity,
  geometry validation, ascending/odd-length windows (1..16,384 B),
  multi-window seeded CRC, reorder/overlap semantics, out-of-window
  writes, BUSY→READY, stale generation, identity mismatch, window/seed
  reprogramming, 16-entry FIFO overflow, DISARM/re-ARM, auto-increment
  bursts, and a 40,000-iteration random action fuzz against an
  independent oracle.
- `test/bench_proactive_ab.c` + `run_proactive_bench.sh`: table and
  JSON byte-identical across ×2 plain and ×2 ASan/UBSan runs, a2emu65
  cross-check MATCH at 256/2,048/16,384 B.
- `make test`, `make test-asan`, `make bench`, `make rtl-check` PASS
  with `check_gh18.sh` extended to assert the proactive engine links no
  bulkio/reducer symbols and includes no active-engine header.

## 7. RTL and 65C02 SDK (A2-1868)

`rtl/a2fpga_proactive.v` is a Verilog-2001 implementation of this
contract with **zero bus-mastering**: inputs are the card window
($C0CC-$C0CF), the passive bus observation (`bus_we/addr/wdata`) and a
`snoop_adv` pipeline clock-enable (one pulse pops one FIFO entry, the
same pacing as `a2f_pro_cycle()`).  The commit-time window is latched at
ARM, faults are sticky until ARM, and the counters wrap like the C
`uint32_t` fields.

`test/gen_proactive_vectors.c` drives the C contract to produce 43
golden cases / 52,716 cycle-exact records (256 B, 2 KiB, 16 KiB streams,
out-of-window writes, stale generation, bad identity, window
reprogramming, 16-entry FIFO overflow, reorder/overlap, seeded
multi-window CRC and auto-increment bursts).  `rtl/tb_a2fpga_proactive.v`
replays them against the RTL and compares every register read plus the
direct `crc`/`dirty`/`status`/counter wires: **PASS, 0 failures**.
`make rtl-check` also runs verilator lint (clean, `-Wall`) and a Yosys
`synth` stat (8,450 generic cells, 9,002 wire bits, 24 ports) --
generic-cell evidence only, no timing/area claim.

`include/a2fpga_proactive_sdk.h` + `src/a2fpga_proactive_sdk.c` provide
the linkable 65C02 client (`a2fpga_proactive_arm`,
`a2fpga_proactive_query`, `a2fpga_proactive_snapshot`) on the
`a2f_sdk_io_t` transport.  The snapshot wrapper is fail-closed: any
absent/BUSY/INVALID result falls back to an identical software CRC32
plus a conservative full-range dirty bitmap.  The host suite runs the
SDK against the model (64 checks x2, plain + ASan/UBSan); the pinned
LLVM-MOS compiles both SDK sources; `/bin/a2proactive` (apps/maux) links
the SDK through the maux userland transport and passes the repo's
`check-tool-stack.py` and `test-65c02-code.sh` gates.  A bare-metal
65C02 image (`test/proactive_sdk_guest.c`, flat $3000) executes the SDK
in the vrEmu6502 harness on the model card (crc `78825239`, `via_hw=1`,
engine 256 ticks) and on an open-bus card (fail-closed fallback,
`via_hw=0`) -- **a2emu65 is not used for the card path**: it has no card
model and its `$C0xx` reads are not the //e's open bus, so the probe
cannot distinguish a card there (recorded as a SKIP, not evidence).

### A2-1874 Gowin synthesis-prep fit and `/bin/a2proactive` modes

`make synth-gowin` (yosys `synth_gowin -top a2fpga_proactive; stat`)
maps the RTL to Gowin GW2AR-18 primitives against the A2-1862 A2N20v2
classic free budget (12,176 LUT / 11,523 FF / 6 BSRAM):

| build | LUT1-4 | MUX2_LUT5-8 | DFF* | BSRAM |
|---|---:|---:|---:|---:|
| first pass | 4,791 | 3,458 | 953 | 0 |
| **A2-1874 (retained)** | **2,468** | **921** | **953** | **0** |

The 256-way one-hot write decode of the flat dirty bitmap was ~2,800
LUTs; the bitmap is now byte-addressable (`dirty_b[0:31]`, one-hot byte
write, 5-bit byte address on the read port) and the redundant direct
`dirty[255:0]` output is gone — the generator emits a full register
readout before every case end, so DIRTY is still verified through the
port in all 23 cases (40,468 stimuli, cosim 0 failures). 4,791 LUTs was
39% of the free budget (over the 25% trigger); 2,468 is 20.3% and DFF
953 is 8.3% (under 15%).  **SYNTH-prep only — no place & route, no
timing closure; BSRAM 0.**

`/bin/a2proactive` (apps/maux) supports `--self-test` (two deterministic
patterns checked against the local software CRC) and `--bench N` (N
rounds with 60 Hz tick accounting), printing `via_hw=0|1`, `crc`,
`expect`, `dirty0` and `status`; `WOZIX_NO_OFFLOAD=1` /
`WOZIX_OFFLOAD=0` (exact values, `a2f_sdk_init` semantics) force the
software path.  One bounded headless MAME boot of the staged `ws.hdv`
(container `a2-1874-smoke`, 0 leftovers) on a stock Enhanced //e with no
card: `card absent`, `SELFTEST PASS`, `BENCH PASS`, `via_hw=0`,
`crc=78825239`, `ticks=80`.

## 8. Speculative bounded newline-offset index (gh#52, A2-3802)

The proactive engine captures a bounded line index from the same drained
write stream as the reducers, with no second CPU feed.  `CAPS` bit 7
(`A2F_PRO_CAP_LINE_INDEX`) advertises it; `LINE_CAPS` (`$62`) is `$41`
(version 1, 16 entries) and the contiguous `LINE_FLAGS` (`$63`) through
`LINE_HI1` (`$76`) block is readable in one 20-byte auto-increment
burst:

- `LINE_FLAGS`: bit 0 OVERFLOW (>16 LFs), bit 1 UNSUPPORTED (window
  longer than 512 B), bit 2 COMPLETE (clean committed publication).
- `LINE_COUNT` (`0..16`) and `LINE_LO0..15` / `LINE_HI0..1` hold the
  9-bit offsets of `$0A` bytes relative to the armed base.  Count, lows
  and highs are masked to zero unless COMPLETE is set, so a partial
  window, stale generation, unknown/switched bank, gap, overwrite, FIFO
  overflow, reset, DISARM, continuation refusal or fresh ARM never
  exposes a speculative/partial index.
- Overflow and unsupported windows are explicit fallback results (not
  global faults): the exact NL count reducer remains valid and the FS
  layer returns `A2F_PRO_FS_LINE_OVERFLOW`/`_UNSUPPORTED` with a clean
  software rescan (`a2f_pro_fs_line_scan`) and an alive session.
- On the RTL commit edge, a final `$0A` capture writes `line_lo_mem`
  while `line_lo_q` may be prefetching that same entry; the read path
  forwards `drain_off[7:0]` for that case, and the FS IRQ guard brackets
  the whole SDK line-index transaction so an IRQ cannot corrupt
  `EXT_IDX` mid-burst.  `line_lo_mem` remains a single DPX9B block-RAM
  primitive (synth-gowin `DPX9B=1`; `check-gowin-fit.py` displays
  `BSRAM=0` because it counts only `BSRAM*` cell names).

The 65C02 SDK `a2f_pro_sdk_line_index()` checks `CAPS` bit 7 and
`LINE_CAPS`, brackets the 20-byte burst with two STATUS +
GEN_LAT..EPOCH guards (checking sticky fault bits before ARMED, then
session GEN/ID/bank, WRITTEN/LATCH/EPOCH and status), and zeros the
output on interleaving/IO.  A legacy bitstream without
`A2F_PRO_CAP_LINE_INDEX` (`CAPS=0x7F`, `LINE_CAPS=0`) returns
`A2F_PRO_SDK_LINE_UNSUPPORTED`, preserving the FS session for software
fallback.  `a2f_pro_sdk_newline_count()` uses the same guard shape for
the existing 32-bit NL reducer.  `test/bench_line_index.c` measures the
SDK port shape on vrEmu6502: line index lookup 56 accesses = **455
cycles**, count reducer 36 accesses = **299 cycles** (156-cycle index
premium), and a software offset rescan of the 512 B target buffer =
**19,390 cycles** (38 cyc/B; measured 6 valid hits, 2 clean fallbacks,
104 unused slots, 48 offset bytes returned across the benchmark table).
The target 512 B lookup is therefore far cheaper than rescanning; net
savings over the table are **+67,744 cycles** (fallback rows pay the
lookup overhead `-455` and still require rescan, rather than reporting a
phantom `sw-line` saving).  The benchmark enforces this stop condition
and fails if retrieval ever costs more than rescanning.

Evidence: `test/test_a2fpga_proactive_line_index.c` (1125 checks,
plain + ASan/UBSan), `test/test_a2fpga_proactive_fs.c` (mixed delivery
chain, including IRQ-guard lock/unlock balance and legacy CAPS
fallback), `rtl/tb_a2fpga_proactive_line_index.v` (iverilog positive,
overflow/unsupported, chain reset, stale GEN, overwrite, gap, bank,
FIFO, DISARM, reset/rearm, commit-edge prefetch forwarding), regenerated
golden vectors (43 cases / 52,716 stimuli, line registers on every
readout), and `build/bench_line_index` (plain + ASan).
