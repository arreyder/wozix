# A2FPGA Proactive Streaming Reducer — Specification v1.0

Status: **HOST model + matched A/B complete (`A2-1656`), RTL unimplemented.**
See `a2fpga-proactive-spec.md` for the GitHub #19 *passive bus-observed*
mode (A2-1863) that reuses this side-port layout and adds generation/
identity/range tags with fail-closed invalidation.
The register map below is shared by the executable model
(`firmware/wpu-fpga/include/a2fpga_reducer.h`, `src/a2fpga_reducer.c`),
its unit suite (`test/test_a2fpga_reducer.c`, 19,093 checks) and the
matched benchmark (`test/bench_reducer_ab.c`, `test/run_reducer_bench.sh`).

Owner track: **WPU FPGA P1 — Proactive Streaming Reducer (GitHub #19)**:
the first measured FPGA *streaming* acceleration, with configurable
1/2/4 hardware lanes.

## 1. Place in the system

The reducer is the A2FPGA card's second engine, behind the **reserved
bytes of the bulk-I/O window** (`$C0CC–$C0CF`, `a2fpga-bulkio-spec.md`
§2). A 4-byte side-port reaches an indexed register file, so the new
function needs no new decode window and coexists with the A2-1652
bulk copy engine **as a layout neighbour, not as a build dependency**
(GitHub #18): the reducer shares only the engine-free card vocabulary in
`firmware/wpu-fpga/include/a2fpga_card.h` and builds/links/runs without
`a2fpga_bulkio.h`/`a2fpga_bulkio.c`. A card carrying only the reducer (or
only the passive bus tap) is a valid build:

```
$C0CC EXT_IDX   W: register index 0..0x7F, bit 7 = auto-increment
                R: 0x52 ("reducer")
$C0CD EXT_DATA  R/W: indexed register access (auto-increment bumps IDX)
$C0CE EXT_STAT  R: STATUS mirror (BUSY|DONE|ERR|IRQ|ABORTED)
$C0CF reserved
```

The stream is a Main/Aux RAM window (`$0200–$BFFF`) or the LC
(`$D000–$DFFF`, bank 1, caller-proven), read once, in order. A bus-snoop
front end (CPU writes into a snooped window) feeds the same lane
pipeline and is a later wiring of the same contract; the model exposes
the pipeline through the supported RAM path.

## 2. Lanes

`R_LANES` selects 1, 2 or 4 lanes (codes 0/1/2). The lanes process
**interleaved positions**: byte at stream position `p` is handled by
lane `p mod N`. Every reduction here is associative, so the merged
result is lane-count independent; the per-lane readbacks expose the
partials for inspection. CRC32/FNV-1a are serial dependencies and always
run on **lane 0** (`STATUS[5:4]` reports the active lanes, which is 1 for
hash ops regardless of the config).

The lane stage runs behind the stream FIFO at `A2F_RDC_LANE_*` cycles
per byte; the wall time of a burst is `max(1, ceil(lane_cost/lanes))`
cycles per byte — the bus delivers at most one byte per cycle, so
bus-bound ops (cost 1) gain nothing from extra lanes while histogram,
match and min/max do.

## 3. Register file (indexed)

| idx | name | R/W | meaning |
|---|---|---|---|
| 0x00 | `ID` | RO | 0x52 |
| 0x01 | `VER` | RO | 0x10 |
| 0x02 | `CAPS` | RO | HIST, SUM32, MINMAX, MATCH, CRC32, FNV1A, SEED, LANES (0xFF) |
| 0x03 | `CTRL` | W | START, ABORT, IRQ_EN, LC_EN, SRC_AUX |
| 0x04 | `STATUS` | RO | BUSY, DONE, ERR, CLAMP, IRQ, ABORTED, ACTIVE[5:4] |
| 0x05 | `ERRCODE` | RO | OP/LEN/RANGE/LC/LANES/GEOM |
| 0x06 | `OP` | W | HIST/SUM32/MINMAX/MATCH/CRC32/FNV1A/ADLER32/LANES |
| 0x07 | `LANES` | W | 0 = 1, 1 = 2, 2 = 4 |
| 0x08/09 | `SRC_LO/HI` | W | stream start |
| 0x0A/0B | `LEN_LO/HI` | W | byte count (1..0xFFFF, clamped to the space) |
| 0x0C | `PATLEN` | W | 1..4 for MATCH |
| 0x0D..10 | `PAT0..3` | W | pattern bytes (oldest first) |
| 0x11..14 | `MASK0..3` | W | 0xFF exact, 0x00 wildcard, else bit mask |
| 0x15 | `LANE_SEL` | W | lane for the per-lane readbacks |
| 0x16/17 | `MOVED_LO/HI` | RO | bytes consumed |
| 0x18 | `HIST_IDX` | W | bin 0..255 (selected lane) |
| 0x19/1A | `HIST_LO/HI` | RO | bin value, 16-bit saturating |
| 0x1B | `LANE_SUM` | RO | 4 bytes LE (selected lane) |
| 0x1F/20 | `LANE_MIN/MAX` | RO | selected lane |
| 0x21/25 | `LANE_MINIDX/MAXIDX` | RO | 4 bytes |
| 0x29/2D | `LANE_MATCH/HASH` | RO | 4 bytes |
| 0x31 | `TOTAL_SUM` | RO | merged, 4 bytes |
| 0x35/36 | `TOTAL_MIN/MAX` | RO | merged |
| 0x37/3B | `TOTAL_MINIDX/MAXIDX` | RO | first occurrence, merged |
| 0x3F | `TOTAL_MATCH` | RO | merged, 4 bytes |
| 0x43 | `IRQ_ACK` | W | write 1 clears STATUS.IRQ |
| 0x44..47 | `CRC_SEED` | RW | 32-bit LE lane-0 running state (A2-1683) |
| 0x48 | `LANECFG` | W | lane 0 mode (bits 0..3), lane 1 mode (bits 4..7) (A2-1688) |
| 0x49 | `CAPS2` | RO | ADLER32, XOR32, DUAL (A2-1688) |
| 0x4A..4D | `LANE1_SEED` | RW | 32-bit LE lane-1 seed (A2-1688) |
| 0x4E..51 | `LANE1_HASH` | RO | 32-bit LE lane-1 result (A2-1688) |

Multi-byte values are little-endian over consecutive indices, so the
driver sets `EXT_IDX | 0x80` once and bursts `EXT_DATA` reads.

**`CRC_SEED` (A2-1683).**  A 32-bit RW register holding the CRC-32
*running state* before the final xor; reset value `0xFFFFFFFF` (a fresh
digest).  `A2F_RDC_OP_CRC32` starts from it instead of always starting
fresh, so a caller streams a multi-window file natively: seed window 0
with `0xFFFFFFFF`, then seed window k with `previous LANE_HASH ^
0xFFFFFFFF`.  `CAPS.SEED` advertises the register; a card without it
reads 0 and the SDK falls back to per-window `crc32_combine()`.  The
default value reproduces the single-window `A2F_RDC_OP_CRC32` result
exactly, so existing callers are unchanged.

## 4. Operations

* **HIST** — 16-bit saturating per-lane bins (the driver merges lanes in
  software when it wants a whole-stream histogram; the unit suite proves
  the lane bins sum to the whole-stream oracle).
* **SUM32** — per-lane 32-bit sums, merged with carries.
* **MINMAX** — minimum and maximum byte with their **first occurrence**
  stream indices, per lane and merged (ties resolved to the earliest
  index).
* **MATCH** — masked 1..4-byte pattern count. Every start position
  `p = 0..len-patlen` is evaluated (overlapping counts, e.g. `"aa"` in
  `"aaaaa"` counts 4); the mask compares bitwise,
  `(b & mask) == (pat & mask)`. This is the `wc -l` (`'\n'`) /
  `grep -c` (pattern) primitive.
* **CRC32** — IEEE 802.3 reflected polynomial, seeded 0 = fresh digest
  (`a2f_crc32` semantics), lane 0.
* **FNV1A** — FNV-1a 32-bit, offset basis `0x811C9DC5`, lane 0.

Errors are decided at `START` before the first bus cycle (no partial
output): bad op/lane code/zero length/pattern length, an operand outside
its space, an LC address without `LC_EN`, or an LC bank mismatch (read
at the save phase, before any byte).

## 5. Main/Aux/LC/IRQ safety

The reducer is **read-only**; it never writes data RAM, never touches
RAMWRT or the LC switches. Its choreography is the bulk engine's,
reduced:

1. At `START` it reads `RDRAMRD` (`$C013`) and `RD80STORE` (`$C018`)
   (plus `RDLCBNK2` for an LC source) and forces 80STORE off with a
   write to `$C000`.
2. It sets RAMRD once (`$C002`/`$C003`) if the stream space needs it,
   reads the window in 64-byte bursts (`A2F_RDC_T_BURST` grant overhead
   each), and restores the saved RAMRD and 80STORE state at `DONE`.
3. An LC source requires `LC_EN` and bank 1 (`RDLCBNK2` bit 7 clear);
   the engine never switches the LC.
4. The waiting CPU must execute from `$D000–$FFFF` (the driver polls
   `EXT_IDX = STATUS` and reads `EXT_DATA`, both I/O; a Main-RAM poll
   loop would fetch the wrong bank while RAMRD is engine-owned).
5. Bursts bound IRQ deferral (one grant turnaround per 64 bytes); ABORT
   stops at a byte boundary and restores the switches.

## 6. Cycle model and measured A/B

One cycle = one PHI2 cycle at 1.023 MHz. Constants live in
`a2fpga_reducer.h`:

| item | cycles |
|---|---:|
| `START` → first action | 12 |
| status save (RAMRD + 80STORE, +1 for LC) | 2 (+1) |
| force 80STORE off | 1 |
| RAMRD set / restore | 1 / 1 |
| per 64-byte burst | 4 |
| per byte | `max(1, ceil(lane_cost/lanes))` |
| lane costs | HIST 3, MATCH 2, MINMAX 2, SUM32 1, CRC 1, FNV 1 |
| `DONE` visible | 6 |

`make -C firmware/wpu-fpga bench` runs the matched A/B (hand-assembled
65C02 loops on vrEmu6502 vs the model through a real indexed-port MMIO
driver, results bit-identical to the software and the C oracle):

| op | n | 65C02 SW | reducer (1 lane) | reducer (2/4 lanes) | best speedup | N\* |
|---|---:|---:|---:|---:|---:|---:|
| sum32 | 4096 | 100,630 | 4,598 | 4,598 | 21.9× | 3.9 B |
| freq (1-byte) | 4096 | 78,190 | 8,722 | 4,626 | 16.9× | ~6.6 B |
| linecount | 4096 | 74,078 | 8,722 | 4,626 | 16.0× | ~7.0 B |
| minmax | 4096 | 95,303 | 8,658 | 4,562 | 20.9× | 1.8 B |
| crc32 | 4096 | 242,022 | 4,598 | 4,598 | 52.6× | 0.7 B |
| sum32 | 256 | 6,372 | 518 | 518 | 12.3× | — |
| minmax | 64 | 1,658 | 342 | 278 | 5.96× | — |

The wall cost per case is the driver's MMIO setup + poll (188–252 CPU
cycles, 12–14 indexed register accesses at ~14 cycles each) plus the
engine's stream time; a 4,096-byte stream is 4,374 engine cycles at
1.06 cyc/B. Break-even `N* = (hw_fixed − sw_fixed)/(sw_slope −
hw_slope)`: 0.7–7.0 B for every op, so **every size measured (64 B and
up) wins**, and the lane count only matters for the 2–3 cyc/B ops
(freq/linecount/minmax: ~1.9× from 1 to 2 lanes at 4,096 B; sum32/CRC
are bus-bound). The `a2emu65` cross-check runs the same CRC32 image in
both tools and matches exactly (15,254 = 15,254 cycles).

### A2-1679 gate test (64 / 512 / 4096 B)

`make -C firmware/wpu-fpga test` (and `test-asan`) now runs
`test/a2fpga_emu65_reducer_test.c` — 45 cases (5 ops × {64, 512, 4096} B
× {1, 2, 4} lanes) with the same engine, and **requires every row to be
bit-for-bit equal**.  Measured cycles (vrEmu6502, 1.023 MHz):

| op | 64 B SW | 64 B HW | 512 B SW | 512 B HW | 4096 B SW | 4096 B HW | best speedup | N\* |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| sum32 | 1,725 | 314 | 12,650 | 790 | 100,630 | 4,598 | 21.9× | 3.9 B |
| freq (1-byte) | 1,381 | 342 | 9,850 | 818 | 78,190 | 4,626 | 16.9× | 6.6 B |
| linecount | 1,317 | 342 | 9,338 | 818 | 74,078 | 4,626 | 16.0× | 7.0 B |
| minmax | 1,658 | 278 | 12,003 | 754 | 95,303 | 4,562 | 20.9× | 1.8 B |
| crc32 | 3,981 | 314 | 30,370 | 790 | 242,022 | 4,598 | 52.6× | 0.7 B |

HW columns are the best lane count (4 for freq/linecount/minmax, any for
sum32/crc32, which are bus-bound); `hw_eng` is 4,374 engine cycles at
4,096 B and `hw_cpu` 188–252 for the MMIO setup + poll.  The same
`N*` fits as the bench above: every measured size wins.

### A2-1688 configurable streaming lanes

`LANECFG` selects two independent algorithms that run over the same 4 KiB
window in **one pass** (mode: 0 off, 1 CRC32, 2 ADLER32, 3 XOR32, 4
FNV1A32).  Lane 0 uses `CRC_SEED` and reports at `LANE_HASH`; lane 1 uses
`LANE1_SEED` and reports at `LANE1_HASH`.  `OP = ADLER32` runs a single
seeded Adler-32 (result at `LANE_HASH`), and `OP = LANES` runs the
configured pair.  `CAPS2` advertises ADLER32/XOR32/DUAL; a card without it
reads 0 and the SDK falls back to two 65C02 passes.  The per-byte engine
cost is the slower of the two lane costs (CRC/XOR/FNV 1, Adler 2), divided
by the SIMD `LANES` count, so a dual CRC32+ADLER32 pass costs no more than
the Adler lane alone.

`a2fpga_emu65_reducer_test.c` measures the 65C02 software baseline
(two separate passes for the dual case) against the reducer (one pass):

| mode | n | 65C02 SW | reducer | speedup | == zlib |
|---|---:|---:|---:|---:|:--:|
| ADLER32 | 4096 | 362,960 | 8,750 | 41.48× | yes |
| ADLER32 | 8192 | 725,899 | 17,198 | 42.21× | yes |
| CRC32+ADLER32 | 4096 | 604,982 | 8,899 | 67.98× | yes |
| CRC32+ADLER32 | 8192 | 1,209,809 | 17,347 | 69.74× | yes |

Fabric delta (12k expansion): the second lane's state/adder is ~180 LUT +
40 FF plus the 8-byte LANECFG/seed register file; the ALU is shared, so the
dual-lane build stays inside the existing 12k lane budget.

### A2-1683 multi-window seeded CRC32

`a2fpga_emu65_reducer_test.c` also streams 8 KiB / 16 KiB through the
reducer in 2–4 windows with the `CRC_SEED` register (unaligned tails
included) and requires the joined result to equal the one-shot 65C02 CRC
and host `zlib.crc32` (`F8D456F3` for 8 KiB, `7865CBEF` for 16 KiB of the
bench stream):

| total | window | windows | 65C02 SW | reducer | speedup | == zlib |
|---:|---:|---:|---:|---:|---:|:--:|
| 8192 | 4096 | 2 | 483,910 | 9,308 | 51.99× | yes |
| 8192 | 2048 | 4 | 483,910 | 9,912 | 48.82× | yes |
| 8192 | 2731 | 3 | 483,910 | 9,614 | 50.33× | yes |
| 16384 | 4096 | 4 | 967,686 | 18,616 | 51.98× | yes |

The per-window cost is the same 188–252-cycle MMIO setup + poll, so the
speedup stays ~48–52× with no `crc32_combine()` GF(2) pass on the hot
path.

## 7. Fabric budget (10k reference vs 12k expansion — UNVERIFIED)

> **Unverified estimates (GitHub #18).** No synthesis has been run for
> any of these engines and no 10k/12k part has been fitted. Every LUT/FF
> number below — and in `a2fpga_bulkio.h`/`a2fpga_card.h` — is an
> engineering guess to be replaced by a real synthesis baseline before
> any "ships / does not ship" claim is treated as fact.

Costs: base 900 LUT + 300 FF, per lane 550 LUT + 64 FF
(`a2f_reducer_lut_for_lanes()`); the A2-1652 terms stay
video 3,500 + Mockingboard 1,500 + bulkio 2,900.

| configuration | LUT total | 10k | 12k |
|---|---:|:---:|:---:|
| bulkio + reducer 1 lane | 9,350 | ships | ships |
| bulkio + reducer 2 lanes | 9,900 | ships | ships |
| bulkio + reducer 4 lanes | 11,000 | **no** | ships |
| reducer 1/2/4 lanes, no bulkio | 5,850/6,400/7,500 | ships | ships |
| bulkio + trace + reducer 1 lane | 11,850 | **no** | ships |
| bulkio + trace + reducer 4 lanes | 13,500 | **no** | **no** |

`a2f_budget_plan_check()` (bulkio) now sums the `reducer_lut` term, and
`a2f_reducer_budget_check()` fills the plan for the matrix above: the
10k reference device ships the reducer up to **2 lanes beside bulkio**,
4 lanes requires the **12k expansion**, and the passive trace core
cannot coexist with both engines on 10k. `[bench]` to confirm the real
LUT report on the physical card.

## 8. Discovery and fallback

Probe `EXT_IDX` = 0x52 / `EXT_DATA` at `R_ID`, `R_VER`, `R_CAPS`, or
the `SYS_KSTAT` capability bit convention; when absent or when
`maux_offload_enabled()` is 0 (`WOZIX_NO_OFFLOAD=1` /
`WOZIX_OFFLOAD=0`), the caller runs the pure 65C02 loop it already has
(the benchmark's software side is exactly that class: sum32 ~24.5,
freq/linecount ~19, minmax ~23, CRC32 byte-table ~59 cycles per byte).

## 9. Integration and evidence

1. Kernel/tool hooks (separate assignment): `wc -l`, `grep -c`, byte
   sums, `cksum`'s CRC32 and min/max scans can all ask for the reducer
   and fall back per the discovery rule.
2. The register/command contract is the executable model: RTL is done
   when the card's byte stream and per-lane readbacks match the model
   for the unit matrix and one physical run matches the bench table.
3. `[bench]` items: real grant latency per burst, snoop-window wiring,
   and the LUT report for the lane configurations.
4. Evidence: `firmware/wpu-fpga/{include,src}/a2fpga_reducer.*`,
   `test/test_a2fpga_reducer.c` (19,093 checks plain + ASan/UBSan),
   `test/bench_reducer_ab.c` + `test/run_reducer_bench.sh` (reproducible
   ×2, a2emu65 cross-check), `reports/agent-8/A2-1656.md`.

## 10. `/bin/fpgabench` — native Wozix client (A2-1674)

The portable A2-1660 SDK (`firmware/wpu-fpga/{include,src}/a2fpga_sdk.*`)
now ships as a native 65C02 userland tool.  `apps/maux/fpgabench.c` owns a
direct slot-4 transport (`*(volatile uint8_t *)addr` for the `$C0C0-$C0CF`
window, the `$C000-$C005` RAMRD/RAMWRT softswitches and RAM), a libc
`getenv` wrapper and a 60 Hz `maux_tick()` clock; everything else is the
shared `apps/maux/fpgabench_core.h` the host model test drives.

```
fpgabench --status                 # presence / caps / effective lanes / offload state
fpgabench --bulkio                 # fill, copy, overlap copy, text-page scroll + ticks
fpgabench --reduce                 # sum32, minmax, match, hist, CRC32, FNV1a + ticks
fpgabench --verify                 # offload vs forced 65C02 software, bit for bit
fpgabench [--no-offload] [--lanes 1|2|4]
```

`-h`/`--help` prints the usage and exits 0.  `--no-offload` sets the SDK's
`offload_disabled`; the same switch is read from `WOZIX_NO_OFFLOAD=1` /
`WOZIX_OFFLOAD=0` (exact values) at `a2f_sdk_init`.  `--lanes` selects the
reducer lane encoding (new `a2f_sdk_set_lanes()`, default 4); CRC32/FNV1a
stay on lane 0 because they are serial.  `--status` reports the effective
lane count and the `A2F_RDC_CAP_LANES` capability.

**0 kernel bytes:** no syscall, no driver, no `os/` change; the card is
reached only through the tool's own bus access, and an absent card or a
disabled offload falls through to the SDK's identical software path.

### Guest smoke (MAME, 1 boot)

The workstation image carries `/bin/fpgabench`; one headless `-nothrottle`
boot of the staged copy (`scripts/test-a21674-mame.sh`, container
`a2-1674-smoke`) runs `-h`, `--status` and `--verify --no-offload` and
reads the exit codes + output off the booted volume.  On the stock
Enhanced //e (no A2FPGA card): `-h` exits 0 with the usage,
`--status` exits 0 with `bulkio=absent reducer=absent`, and
`--verify --no-offload` exits 0 with
`verify: result=PASS ops=30 checks=37 mismatches=0 errors=0`.  The same
suite runs in the HOST full-system sim (`os/maux/a2boot/test/sim.c`, 0
MAME boots) and additionally covers `--bulkio`, `--reduce` and
`--lanes 2 --reduce`.

### Footprint and gates

- `fpgabench.bin` **39,506 B**; `__heap_start $A829`, `__bss_end $A81E`;
  soft-stack room to `__stack ($BF00)` = **5,847 B**, largest frame 162 B
  (`main`), 5,429 B spare — `scripts/check-tool-stack.py` PASS
  (127 shipped tools).  Margin to the `$BE00` ceiling = **5,591 B**.
- `scripts/test-65c02-code.sh --built` PASS (0 failures, 0 warnings).
- `make -C firmware/wpu-fpga test` and `test-asan` ×2 PASS; the new
  `test/fpgabench_host_test.c` runs **87 checks, 0 failures** under both
  plain and ASan/UBSan, covering the CLI parser, the present (mocked
  bulkio+reducer models) and absent card, `WOZIX_NO_OFFLOAD=1` /
  `WOZIX_OFFLOAD=0` / `--no-offload`, every op at the edge sizes
  0/1/15/256/4096, the lane counts 1/2/4, the SDK error paths and replay
  determinism.

### SDK integration notes

- **maux user processes run in AUX RAM** (`$C013`/`$C014` read `$80` at
  entry), so their code and data are in the selected aux bank.  The SDK's
  software path toggles RAMRD/RAMWRT for its data accesses; a toggle to
  MAIN would also redirect the CPU's instruction fetch and the tool would
  execute garbage (the bulkio spec's "execute from `$D000-$FFFF` while the
  switches are engine-owned" rule, restated for the fallback).  The
  `fpgabench` transport therefore **keeps the process's own mapping**: the
  RAMRD/RAMWRT writes are dropped, MAIN-space SDK accesses read/write the
  process's aux memory, and the status reads still report the real switch
  state so the SDK saves/restores it correctly.  A HOST-sim trace with the
  writes *not* dropped is the evidence: `--dbg-sum` executed one
  `$C002` write and never reached its `printf` (guest `$?` = 128).
- `a2f_bulkio_text_addr()` is inlined into `a2fpga_sdk.c` (A2-1674), so the
  portable SDK no longer needs the host model TU (`a2fpga_bulkio.c`) at
  link time; the guest links the SDK alone.
- The lane field and `a2f_sdk_set_lanes()` are additive: the default stays
  `A2F_RDC_LANES_4`, so the A2-1660 unit suite (134 checks) is unchanged.
