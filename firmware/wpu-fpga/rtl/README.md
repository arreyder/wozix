# A2FPGA RTL handoff — register file, golden vectors, and checks

This directory is the **machine-checked handoff contract** between the
executable C models (A2-1652 bulkio, A2-1656 streaming reducer) and a
future RTL implementation:

```
rtl/a2fpga_regs.v      synthesis-oriented Verilog-2001 register file,
                       window decode, indexed reducer side-port, and the
                       LC-refusal / hostile-state capture invariants
rtl/tb_a2fpga_regs.v   self-checking register-file testbench (probe,
                       descriptor latches, LC refusal, state capture)
rtl/a2fpga_passive_tap.v      passive cycle-timestamped bus-event ring
                              with the address/R-W/slot/flag/trigger
                              filter (A2-1862); input-only bus pins,
                              8-byte timestamped records, overflow
                              counter + sticky bit, eviction shadow
rtl/tb_a2fpga_passive_tap.v   self-checking ring/overflow/filter
                              testbench for the tap
rtl/a2fpga_tap_mmio.v         slot-register wrapper around the tap
                              (A2-1871): 16-byte window at
                              $C080+(slot<<4), filter/status/overflow/
                              drain registers, ARM/RESET/sticky-clear,
                              BRAM-latency drain pipeline
rtl/tb_a2fpga_tap_mmio.v      C-vs-RTL vector replay for the wrapper
rtl/tap_pnr_top.v             P&R/timing probe top (A2-1886): the
                              wrapper driven by an internal LFSR with
                              only clk/reset/4 status pins
rtl/tap_pnr_top.cst           probe pin constraints (card clk=4, S1=88)
```

The passive-tap golden vectors are emitted by the host model
(`test/test_a2fpga_passive_tap.c --emit-vectors`); the MMIO wrapper
vectors come from `test/test_a2fpga_tap_guest.c --emit-mmio-vectors` and
the end-to-end guest run (`test/test_a2tapctl_e2e.c
--emit-vectors-io/--emit-vectors-slot`, replayed with
`-DE2E_RING_AW6`). `make rtl-check` regenerates all of them twice,
replays them through the `--check-*` modes, and runs the testbenches
under iverilog when it is installed. The vector files are decimal so the
Verilog bench can parse them with `%d`.

The guest CLI `guest/a2tapctl.c` (A2-1872) is built on the guest helper
and compile-checked for 65C02 by `rtl-check`; `docs/hardware/wpu/
a2fpga-passive-tap-synth.md` records the Yosys `synth_gowin -family
gw2a` fit probe (4 BSRAM blocks at the default `RING_AW=10`) and the
A2-1886 `nextpnr-himbaechel-gowin` P&R/timing result (156 MHz vs the
54 MHz logic clock). `make synth-gate` and `make par-gate` re-run the
two gates; `test/check_synth_stat.py --selftest` runs in `make test`.

## Contract owned by `a2fpga_regs.v`

| area | behaviour |
|---|---|
| window | `$C0C0–$C0CF`: offsets 0x0–0xB bulkio, 0xC–0xF reducer side-port (`EXT_IDX`, `EXT_DATA`, `EXT_STAT`) |
| identity | bulkio `0xB1/0x10/0x7F` at 0x1/0x2/0x3; reducer `0x52` from `EXT_IDX` |
| locking | descriptor writes ignored while BUSY; only `ABORT` (bulkio CTRL bit 1, reducer CTRL bit 1 via the port) and IRQ_ACK pass |
| LC refusal | a bulkio LC operand (`MODE` bit 4/5) without `LC_EN`, or any LC start with bank 2 live, raises the refusal pulse **before** the engine strobe; the reducer refuses `CTRL.LC_EN` with bank 2 live |
| hostile state | `RDRAMRD` / `RD80STORE` are captured at START into `saved_*`; the engine's restore path can only put those values back (the `A2FPGA_SIM` assertion block enforces it) |
| readbacks | bulkio STATUS/MOVED/ERRCODE; reducer STATUS/ERRCODE/MOVED plus the merged and per-lane result registers, read as little-endian byte runs with auto-increment |

The engine datapaths (copy/fill/scroll address generators, lane pipeline)
are deliberately **not** in this skeleton: they hang off the
`b_*`/`r_*` handshake ports and are the next RTL milestone.

## Golden vectors

`test/gen_rtl_vectors.c` drives the executable models through scripted
scenarios and emits a deterministic vector file:

```
CASE <name> KIND <bulkio|reducer>
SWITCH ramrd=<0|1> store80=<0|1> lc_bank2=<0|1>
MEM <addr> <bytes...>          initial memory image (hex)
W <addr> <byte>                stimulus bus write
E <addr> <byte>                expected bus readback
R <KEY> <hex>                  expected model state (MOVED, ERRCODE,
                               STATUS, switches, RAMHASH, RESULT, SWORACLE)
```

Coverage: probe reads, copy/fill/scroll, `$C000` range refusal (with a
RAM hash proving no partial output), LC misuse and bank-2 refusal,
hostile-state restore, IRQ completion, abort, and the reducer with
1/2/4 lanes (sum32, minmax, match, hist bin, crc32, fnv1a). `RAMHASH` is
FNV-1a over Main+Aux+LC1, so any stray write fails the check.

`make -C firmware/wpu-fpga rtl-check`:

1. regenerates the vectors twice and requires byte-identical output;
2. **replays** every stimulus through the models and compares every
   expected readback/state (a drift between generator and models fails);
3. recomputes each reducer stream result with the software oracle
   (`SWORACLE`) — an independent value check;
4. runs `iverilog`/`verilator` on `tb_a2fpga_regs.v` **if installed**,
   otherwise prints that the simulator is absent and exits 0 (the
   vectors are still machine-checked against the models).

The same vector file is the stimulus a full-engine RTL testbench should
reuse, so the C checker and the future RTL sim stay in lockstep.

## Config 2 (A2-4210/A2-4213, GH #69): 280x192 1-bpp default, RING_AW=10, Discovery v2

**Status: NON-DEPLOYABLE / simulation-first. ZERO flashing authorized, ZERO
bitstream deployed, ZERO guest/kernel/SDK bytes changed.** A2-4210 made Config 2
the `a2fpga_raster`/`a2fpga_coproc_top`/`a2fpga_hdmi_overlay` default while
retaining the legacy 128x120 geometry through explicit parameter overrides:

- `a2fpga_raster.v` defaults: `FB_W=280, FB_H=192, FB_BPP=1, FB_STRIDE=36,
  FB_BANKS=4, RING_AW=10, TARGET_CLASS=1`. Legacy override: `FB_W=128,
  FB_H=120, FB_STRIDE=16, FB_BANKS=1, RING_AW=9` (128x120 stays the legacy
  P&R-probe geometry; `coproc_raster_pnr_top`/`coproc_ring9_overlay_pnr_top`
  pin it explicitly).
- Framebuffer: explicit bank-split `FB_BUF_BYTES = FB_BANKS * 2,048 = 8,192 B`
  per buffer, two double-buffered frames = 16,384 B total = **8 SDPB BSRAM**
  (4 x 2,048 B banks per buffer, `{buf,byte}` addressing, port A write / port B
  shared engine-read then scanout-read). Visible storage is 192 rows x 36 B
  = 6,912 B/frame (280 pixels in the low 35 B + 1 B stride pad per row);
  CLEAR commits `CLR_LAST=6911` -> **6,912 clear cycles**. The pool is shared
  and parameterized for future selectable modes: **140x192 4-colour (2 bpp)**
  and **160x120 16-colour (4 bpp)** reuse the same banks/stride shift-adds
  (16/36/72/80/288) with sub-byte addressing hooks; those future modes are not
  selected by Config 2 today. Zero-DSP Bresenham with all 8 octants, 9-bit X
  (`CTRL[5:4]` = `X1[8]/X0[8]` on DRAW_LINE), 8-bit Y, bounds reject
  `x>=280`/`y>=192`, RTL-01/03/04 coherence invariants (soft-reset priority
  blocks same-cycle port-A write, stolen-cycle scanout metadata hold, COLOR
  bit0 latched at DRAW_LINE accept).
- Discovery v2 (`CAP_ABI=0x02`, `TARGET_CLASS=0x01`): `0x9 CAP_SEL`
  (`0x00..0x11`), `0xA CAP_DATA` RO, `0xB CAP_ABI=0x02`, `0xC TARGET_CLASS=0x01`,
  `0xD RING_AW=10`, `0xE FB_FORMAT=0x01`, `0xF` fail-closed. Indexed table:
  ABI=0x02, TARGET_CLASS=0x01, FB_W=280, FB_H=192, FB_BPP=1, DOUBLE_BUF=1,
  RING_AW=10, FEATURE_LO=LINE_RASTER, reserved=0, `'W'`, `'P'`, FB_FLAGS=0x0F,
  FB_STRIDE=36, MODE_CAPS. Legacy `0x0 CTRL, 0x1 STATUS, 0x2 ID=0x52`,
  `0x4-0x7 X0/Y0/X1/Y1` (9-bit X), `0x8 COLOR`; legacy CAPS 0x07 is superseded
  by Discovery v2.
- HDMI overlay: per-axis `SRC_W/SRC_H/SCALE_X/SCALE_Y`; Config 2 maps 280x192
  at 2x2 to **560x384 at HDMI x=80..639, y=48..431** (exact Apple active
  window inside 720x480), standard Apple II 16-colour palette RGB444->RGB888,
  2-stage alignment, combinational **0-cycle bypass** when disabled or
  `ENABLE_RASTER=0` (raster/overlay outputs tied low/low). `ENABLE_RASTER=0`
  removes `u_raster`/`u_overlay` BSRAM/logic at compile time.

### Config 2 HOST regression evidence

| Check | Result |
|---|---|
| `make raster-check` (post `(201,11)` fix) | **PASS** `TB_RASTER PASS ops=190`; clear=6,912, cube 12 edges=2,254 cycles, mesh64 128 edges=4,192 cycles, lit=1102/2342/1676; `raster_ref: frames=3 pixels=161280 mismatches=0`; PPM sha256 `d9ae16e2…`, `7076026c…`, `c54bbbf9…`; Verilator lint OK |
| `VERILATOR= make test` (portable path) | **PASS**, explicit `coproc-shim-check: optional Verilator lint/TB not run (verilator absent; explicit target requires it)`, all other host/CLI/selftests PASS |
| `make test` (full path) | **PASS**, including Verilator `TB_COPROC_SHIM PASS` and `coproc-shim-check: PASS` |
| `make coproc-pnr` / `make coproc-ring9-pnr` | legacy **PASS** fit 3,853/4,261 LUT, 1,513/2,880 DFF, 5/5 BSRAM; min **109.29** / median 116.29 / max 128.29 MHz (seeds 114.39/128.29/114.69/116.23/109.29/116.67/117.34/116.35); ring9 **PASS** fit 5,359/6,088 LUT, 2,024/2,880 DFF, 5/5 BSRAM; min **114.46** / median 121.05 / max 123.85 MHz (seeds 114.46/121.05/116.50/121.05/123.85/120.77/122.84/122.26); all NON-DEPLOYABLE-PROBE |
| `make coproc-invariants` / `raster-synth` | clean bench + 5/5 mutants caught; Config 2 = 8 BSRAM / 0 DSP, legacy override = 2 BSRAM / 0 DSP |
| `python3 -I -B test/check-probe-labels.py` | PASS (all probe artifacts labelled after doc updates) |

### Real vendor Gowin EDA V1.9.11.03 full-card qualification (A2-4213)

Commands (offline, `NON-DEPLOYABLE-PROBE`, **never flash**):

```
A2_MB4_PROFILE=1 A2_RING_AW=10 A2_ENABLE_RASTER=1 BUILD_DATETIME=20261229000000 \
  A2N20V2_GOWIN_WORK=/tmp/wozix-A2-4213-cfg2 bash firmware/wpu-fpga/synth/run_a2n20v2_ring9_gowin.sh
A2_MB4_PROFILE=1 A2_RING_AW=10 A2_ENABLE_RASTER=0 BUILD_DATETIME=20261229000000 \
  A2N20V2_GOWIN_WORK=/tmp/wozix-A2-4213-bypass bash firmware/wpu-fpga/synth/run_a2n20v2_ring9_gowin.sh
```

Both runs produce `ok=true`, `0 ERROR`, all Timing/TNS rows `0.000`/0
endpoints (Setup and Hold), and pass `check_a2n20v2_gowin_report.py`:

| Profile | Logic `LUT/ALU/ROM16` total (breakdown) | SSRAM | REG | BSRAM | DSP | `clk_logic` | `clk_pixel` | `clk_hdmi` | TNS/ERROR |
|---|---:|---:|---:|---:|---:|---:|---:|---|---|
| **MB4 Config 2** (`ENABLE_RASTER=1`) | **8,208** (6,710 LUT, 1,474 ALU, 24 ROM16) | 24 | **4,245**/15,750 (4,226 logic FF + 19 I/O FF) | **41/46** (SDPB 40 + pROM 1; **5 free**) | **13/24** (4 MULT18X18 + 11 MULTADDALU18X18; **0 added**) | **71.603 MHz** (>=54) | **44.761 MHz** (>=27) | no timed paths (TNS 0.000/0) | **0.000/0; 0 ERROR** |
| **MB4 bypass** (`ENABLE_RASTER=0`) | **7,633** (6,329 LUT, 1,280 ALU, 24 ROM16) | 24 | **4,070**/15,750 (4,051 logic FF + 19 I/O FF) | **33/46** (SDPB 32 + pROM 1; **13 free**; **0 raster BSRAM**) | **13/24** | **58.035 MHz** (>=54) | **47.252 MHz** (>=27) | no timed paths (TNS 0.000/0) | **0.000/0; 0 ERROR** |

Hierarchy preservation assertions from the real Gowin resource report:
Config 2 `u_coproc_shim` 10 REG/11 LUT; `u_coproc` 2 REG/271 LUT; `u_tap` rows
163 REG/10 ALU/289 LUT + 169 REG/171 ALU/171 LUT/**4 BSRAM**; `u_pro` 870
REG/234 ALU/1,538 LUT/8 SSRAM; `g_raster.u_raster` 148 REG/166 ALU/293
LUT/**8 BSRAM**; `u_overlay` 26 REG/30 LUT. Bypass: `u_coproc_shim` 10 REG/10
LUT; `u_coproc` 1 REG/218 LUT; `u_tap` rows 163 REG/10 ALU/295 LUT + 169
REG/171 ALU/174 LUT/**4 BSRAM**; `u_pro` 870 REG/234 ALU/1,526 LUT/8 SSRAM;
**`u_raster`/`u_overlay` absent** (0 raster BSRAM).

Production WPU RTL vs board/base accounting from the **real Gowin hierarchy
report self-cells** (no LFSR probe instrumentation is present in the full-card
flow; open-source probe numbers in sections 2/3 below are historical and are
not used in this signoff):

| Accounting (Config 2 / bypass) | REG | LUT | ALU | ROM16 | BSRAM | SSRAM | DSP |
|---|---:|---:|---:|---:|---:|---:|---:|
| Production WPU rows, Config 2 (`u_coproc_shim`, `u_coproc`, two `u_tap` rows, `u_pro`, `g_raster.u_raster`, `u_overlay`) | 1,388 / 1,213 | 2,603 / 2,223 | 581 / 415 | 0 / 0 | 12 / 4 | 8 / 8 | 0 / 0 |
| Remaining upstream board/base (including stripped MB4 profile) | 2,857 / 2,857 | 4,107 / 4,106 | 893 / 865 | 24 / 24 | 29 / 29 | 16 / 16 | 13 / 13 |
| **Full-card total** | **4,245 / 4,070** | **6,710 / 6,329** | **1,474 / 1,280** | **24 / 24** | **41 / 33** | **24 / 24** | **13 / 13** |

`u_overlay` is optimized away in bypass; Config 2 adds **8 BSRAM** over bypass
(`u_raster` 0 -> 8; 6 more than the legacy 2-BSRAM raster) and **575 logic
cells** total (8,208 - 7,633, including overlay), still closing at 41/46 BSRAM
with 5 blocks free. A2-4213 also added two behavior-preserving timing fixes:
`a2fpga_proactive.v` stores base-relative offsets at enqueue (removing the
dequeue 16-bit subtract) and uses a flat `base_plus_len > 0xC000` boolean;
`coproc_pnr_top.v` ties its unused scan inputs and registers `rdata_q` before
the fold; `coproc-pnr` now parallelizes its 8 seeds with `A2_MAKE_JOBS`.
Owner flashing approval remains required.

## Slice 2 (A2-4138, GH #69/#93): Bank-2 raster integration & Slot-4 coexistence

**Historical legacy 128x120 probe details (kept for A2-4138/A2-4176 context;
Config 2 above is the current default). `NON-DEPLOYABLE` (simulation-first;
NO bitstream deployed, ZERO flashing, ZERO 65C02 guest/kernel bytes).**
`a2fpga_raster` is wired into the unified single-slot `a2fpga_coproc_top.v` as
**Bank 2** (`$C0CF <- 8'h02`), with the existing Bank 0 passive tap (reset
default) and Bank 1 proactive side-port unchanged. `ENABLE_RASTER=0` is a
compile-time hardware bypass: Bank 2 writes fail closed (bank unchanged), the
rasterizer is not instantiated, and every scanout/status output is tied low.
In the historical A2-4138 128x120 profile Bank 2 exposed
`0x0 CTRL, 0x1 STATUS, 0x2 ID=0x52, 0x3 CAPS=0x07, 0x4-0x7 X0/Y0/X1/Y1,
0x8 COLOR`, with `0x9-0xF` fail-closed; Config 2 replaces that with Discovery
v2 above. The top-level scanout
ports use the exact `a2fpga_raster` contract (`scan_x`, `scan_y`,
`scan_vblank` -> registered `overlay_active`, `overlay_pixel`,
`overlay_color`; plus `raster_busy`, `raster_front_buf`) and are independent
of the active bus bank so the HDMI compositor can sample the front buffer
while Bank 0/1 traffic or a Bank-2 line draw is in flight.  Switching
`$C0CF` away from 2 never resets or stalls an in-progress `DRAW_LINE`; the
raster register file is selected only while `bank==2`, so Bank 0/1 writes can
never leak into Bank 2.

### RTL simulation evidence (iverilog, HOST-only)

| Check | Result |
|---|---|
| `make raster-check` (historical 128x120 geometry, `tb_a2fpga_raster.v` + `raster_ref.c`, 3 frames) | **PASS**, `frames=3 pixels=46080 mismatches=0`; PPM hashes `ddea7ea8…`, `3c09386f…`, `c635209f…`; Verilator lint OK |
| `make coproc-bank2-check` (historical 128x120 geometry through Bank 2 of `a2fpga_coproc_top`) | **PASS**, `TB_COPROC_BANK2 PASS ops=190 pixels=46080`; `raster_ref: frames=3 pixels=46080 mismatches=0`; clear 1,920 / cube 1,222 / mesh64 2,542 busy cycles |
| `make coproc-check` (`tb_a2fpga_coproc_top.v`, INV1-5 + Bank 2) | **PASS**, `coproc-top: PASS`; reset bank 0; mid-`DRAW_LINE` `0->2->0->1->2` while MB4/Bank 0 writes and Bank 1 IDTAG read/write execute (8/8 busy, no data leak); scanout **15,360/15,360** pixels bit-exact, color `0xF`; concurrent back draw + Bank 0/1 traffic + front scanout **15,360/15,360** bit-exact; `ENABLE_RASTER=0` bypass rejects bank 2 select and holds all raster outputs 0 |
| `make coproc-invariants` (`check-coproc-invariants.py`) | **PASS**, clean bench + **5/5** mutants caught (`INV1` ownership, `INV2` absent/unmapped, `INV3` SDK ops, `INV4` bus drive, `INV5` reset/overflow isolation) |

All tests are simulation/HOST only; no MAME, no hardware, no flashing.

### Integrated GW2AR-18 Yosys + nextpnr-himbaechel-gowin numbers

Tools on host: Yosys `0.52` (`synth_gowin -family gw2a`), Nextpnr
`himbaechel-gowin` device `GW2A-LV18QN88C8/I7` / family `GW2A-18C`,
constraints `rtl/coproc_raster_pnr_top.cst` (same package pins as
`coproc_pnr_top`: clk=4, reset_n=88, status_out[0..3]=87/70/73/31).
**These are open-source GW2A-18C P&R probe estimates, NOT proprietary Gowin
EDA full-chip HDMI+MB4 synthesis and NOT full-card timing signoff; the probe
has no card pins and is never flashable (`NON-DEPLOYABLE-PROBE`).**

| Profile (`coproc_raster_pnr_top`, all `ENABLE_RASTER=1` unless noted) | LUT1 | LUT2 | LUT3 | LUT4 | LUT1-4 total | MUX2_LUT5-8 | DFF* total | BSRAM (DPB / DPX9B / SDPX9B) | DSP |
|---|---:|---:|---:|---:|---:|---:|---:|---|---:|
| Standalone `a2fpga_raster` (`raster-synth`) | 36 | 64 | 125 | 173 | 398 | 90 | 165 | **2** (2 DPB / 0 / 0) | **0** |
| Integrated, shipping tap `RING_AW=10` (1,024 rec = 4 BSRAM) | 1004 | 411 | 612 | 1539 | **3,566** | 1,277 | **1,677** | **7** (2 DPB / 5 DPX9B / 0) | **0** |
| Integrated, resource-closed `RING_AW=9` (512 rec = 2 BSRAM) | 1306 | 367 | 684 | 1545 | **3,902** | 1,584 | **1,674** | **5** (2 DPB / 1 DPX9B / 2 SDPX9B) | **0** |
| Integrated `ENABLE_RASTER=0` bypass, `RING_AW=10` | 1001 | 408 | 482 | 1359 | **3,250** | n/a (`ALU` 809) | **1,509** | **5** (0 DPB / 5 DPX9B / 0) | **0** |

`check_coproc_pnr.py` defaults are unchanged (LUT1-4 <= 4,261 = 35% of 12,176
free; DFF* <= 2,880 = 25% of 11,523 free; BSRAM <= 5 of the 6 free blocks;
min Fmax >= 108 MHz = 2x the 54 MHz `clk_logic` constraint). Owner Option 1
for PR #199 (GH #69 comment `8189410175`, 2026-12-29 08:50 CST) passes
`--lut-pct 50` (`6,088` LUT1-4) **only** on the integrated `coproc-ring9-pnr`
target; the 35% baseline remains on `coproc-pnr` and on this
`coproc_raster_pnr_top` Slice-2 probe table:

- **Resource-closed integrated profile (`RING_AW=9`, `make coproc-raster-pnr`):**
  Yosys + 3-seed nextpnr (`COP_RASTER_SEEDS=3`, seeds 1/2/3):
  LUT1-4 **3,902 / 4,261** PASS (32.0% of 12,176 free; 359 under cap),
  DFF* **1,674 / 2,880** PASS (14.5% of 11,523 free; 1,206 under cap),
  BSRAM **5 / 5 gate cap** PASS (5 of 6 classic free blocks; leaves **1 free**),
  DSP **0**.  Fmax: seed1 **112.66 MHz**, seed2 **120.00 MHz**, seed3
  **116.25 MHz** -> min **112.66**, median **116.25**, max **120.00 MHz**:
  **PASS at 54 MHz (+108% margin) and PASS >= 108 MHz 2x-margin gate**
  (`coproc-pnr: PASS`).  This profile reduces the passive-tap ring from
  1,024 to 512 records (parameter only; `a2fpga_coproc_top` default remains
  `RING_AW=10`, existing Bank 0/1 tests unchanged).  Adopting `RING_AW=9` for
  raster-enabled hardware is an explicit owner configuration decision.
- **Shipping-default integrated profile (`RING_AW=10`):** LUT/DFF pass, but
  BSRAM **7 > 5 gate cap** (DPB2 + DPX9B5) and **7 > 6 classic free blocks**:
  with the documented 40/46 classic HDMI+MB4 baseline this totals **47/46
  BSRAM = 1 block over device**, so this profile **FAILS the full-card BSRAM
  budget** and is not claimed as hardware-fit.  3-seed nextpnr Fmax
  (seeds 1/2/3): **107.02 / 109.35 / 107.33 MHz** -> min **107.02**, median
  **107.33**, max **109.35 MHz**: PASS at 54 MHz (+98.2% margin), but min is
  **0.98 MHz below the 108 MHz 2x-margin gate** (critical path is
  `u_pro.drain_off`, not raster).  No threshold was weakened; gate default
  reports fit FAIL (BSRAM 7 > 5) and timing FAIL (min 107.02 < 108).

### Full-card HDMI + MB4 headroom table (documented classic a2n20v2 baseline)

Baseline from the documented classic build (`docs/hardware/wpu/
a2fpga-bus-trace-architecture.md` / `a2fpga-hardware-toolchain-audit.md`):
LUT 8,560/20,736 used (**12,176 free**), Register 4,227/15,750 used
(**11,523 free**), **BSRAM 40/46 used (6 free)**, DSP 14/24 used (10 free).
`make fullcard-timing` (`test/check-fullcard-timing.sh`) prints
**`SKIP/BLOCKED`** (a2fpga_core integrated card top absent; Gowin EDA absent);
it never emits PASS and explicitly rejects standalone probe P&R as full-card
timing.  The table adds the open-source integrated engine deltas for the
resource-closed `RING_AW=9` profile:

| Resource | Classic baseline used | + production integrated RTL (`RING_AW=9`) | + full-width probe total | Device total | Headroom / verdict |
|---|---:|---:|---:|---:|---|
| LUT4 | 8,560 | 4,792 | 5,299 | 20,736 | raw free 7,384 (production) / 6,877 (probe); Option-1 cap 6,088 -> **probe PASS (789 under cap)**; production 1,296 under cap |
| DFF/Register | 4,227 | 1,934 | 1,872 | 15,750 | raw free 9,589 (production); DFF* cap 2,880 -> **probe 1,872 PASS (1,008 under cap)** |
| BSRAM | 40 | 5 (tap 2 + proactive 1 + raster 2) | 5 | **45** | **1 free (97.8% used) -> fits classic budget; PASS <=5 gate cap** |
| DSP | 14 | 0 | 0 | 24 | **10 free; raster 0 DSP** |

With shipping `RING_AW=10` in this historical legacy raster probe, the delta
is LUT 3,566 / DFF 1,677 / BSRAM **7** -> total **47/46 BSRAM (1 over device)**
against the documented classic 40/46 baseline; that open-source legacy probe
table does **not** fit. A2-4210/A2-4213 Config 2 instead uses the stripped MB4
profile (28 BSRAM base) with RING_AW=10 tap 4 + proactive 1 + Config 2 raster 8
= **41/46 real `gw_sh` BSRAM (5 free)**; see the Config 2 section above. The
historical open-source `coproc_pnr_top.v` / Bank 0/1 default behavior remains
untouched.
All numbers remain **NON-DEPLOYABLE / simulation-first**, zero bitstream
deployed, zero hardware flashing; A2-4196 later ran the real `a2fpga_core`
(HDMI + MB4) vendor `gw_sh` flow offline via the parameterized harness, but
those reports are harness/synthesis evidence only, not hardware functional
qualification or flash approval.

## Slice 3 (A2-4176) — approved RING_AW=9 profile + HDMI overlay + full-card shim

Owner-approved initial GW2AR-18 profile: `RING_AW=9`, `ENABLE_RASTER=1`,
and passive prediction preserved (Bank 0 512-record tap = 2 BSRAM, Bank 1
proactive predictor = 1 BSRAM, Bank 2 raster = 2 BSRAM, 5 total; plus 40
classic = 45/46 BSRAM, 1 free). See
`docs/hardware/wpu/a2fpga-ring9-fullcard-integration.md` for the full
integration report, Gates (c)/(d), and exact commands.

- `rtl/a2fpga_hdmi_overlay.v` maps 720x480 HDMI coordinates to the
  rasterizer scanout (default 128x120 -> 512x480 at x=104..615, y=0..479;
  optional 160x96 -> 640x384 at x=40..679, y=48..431), aligns base video
  through 2 clocks, composites the standard 16-color Apple II palette as
  RGB888, and is 100% passthrough when disabled or `ENABLE_RASTER=0`.
  Yosys GW2A: 53 LUT, 52 DFF, **0 BSRAM, 0 DSP**; Verilator -Wall clean.
- `rtl/a2n20v2_coproc_shim.sv` + `rtl/coproc_ring9_overlay_pnr_top.v/.cst`
  provide the full-card Slot-4 hookup (single `$C0C0-$C0CF` decode, no
  MB4 `$C400-$C4FF`/Slot-5 collision, IRQ pass-through; A2-4196 uses local
  synchronous edge detectors from raw `a2bus_if.phi0` instead of the legacy
  `phi0_posedge`/`phi0_negedge` strobes that Gowin 1.9.11.03 pruned) and
  the 8-seed P&R probe. **All probe measurements are NON-DEPLOYABLE-PROBE,
  not full-card a2n20v2 timing closure; never flash.**
- `make hdmi-overlay-check` PASSES: `TB_HDMI_OVERLAY PASS ops=190
  pixels=46080 frames=3 ...` with `raster_ref: frames=3 pixels=46080
  mismatches=0`, 16 palette entries, 160x96 geometry, tap 512/overflow
  88/head 88, proactive CRC 6bc53502/hits 33/range 415, 113 MB4 writes
  interleaved with 230 BUSY samples, zero interference.
- `make coproc-ring9-pnr` runs 8 seeds (`COP_RING9_SEEDS=8`, default) and
  gates under Owner Option 1 LUT1-4 <= 6,088 (`--lut-pct 50` on this target
  only; default/legacy 35% preserved), DFF* <= 2,880, BSRAM <= 5, DSP == 0,
  min Fmax >= 108.0 MHz across all 8 seeds. Production RTL v probe
  instrumentation accounting (Yosys 0.52 `synth_gowin`, full-width
  `rdata[7:0]`/overlay RGB fold preserved):

  | Accounting | LUT1-4 | DFF* | BSRAM | DSP | MUX2_LUT5-8 |
  |---|---:|---:|---:|---:|---:|
  | Production `a2fpga_coproc_top` (`RING_AW=9`, `ENABLE_RASTER=1`) | 4,739 (LUT1 1,465 / LUT2 528 / LUT3 710 / LUT4 2,036) | 1,882 | 5 | 0 | 1,822 |
  | Production standalone `a2fpga_hdmi_overlay` | 53 (LUT2 28 / LUT3 13 / LUT4 12) | 52 | 0 | 0 | 0 |
  | **Production RTL combined** | **4,792** | **1,934** | **5** | **0** | 1,822 |
  | **Probe instrumentation net overhead** | **+507** | **-62** | **0** | **0** | +350 |
  | **Combined probe `coproc_ring9_overlay_pnr_top`** | **5,299** (LUT1 1,642 / LUT2 473 / LUT3 1,284 / LUT4 1,900) | **1,872** | **5** | **0** | 2,172 |

  Full-width probe `stat`: 10,271 cells; DFF bytes types = DFF 252 / DFFC
  638 / DFFCE 560 / DFFE 58 / DFFP 32 / DFFPE 32 / DFFR 75 / DFFRE 205 /
  DFFS 13 / DFFSE 7 = **1,872**; BSRAM 5/5 (2 DPB raster `fb` + 1 DPX9B
  proactive `line_lo_mem` + 2 SDPX9B passive tap `ring_lo`/`ring_hi`);
  ALU 909; DSP 0. Full-width observability + timing closure (A2-4186):
  fold both nibbles of `ov_{r,g,b}[7:0]` and `rdata[7:4]^rdata[3:0]`;
  pipeline `rdata`/overlay outputs in `rdata_q`/`ov_*_q` before fold; drive
  `a2_addr` from registered LFSR bits; flat 118-entry readback `case` in
  `a2fpga_proactive.v` (identical behavior, removes priority/subtraction
  chain); no passive-prediction functionality pruned. 8-seed nextpnr:
  `fit PASS (bsram=5/5 (6 free of 46 GW2AR-18) lut=5299/6088 dff=1872/2880)`;
  `timing PASS (min=119.01 median=125.65 max=131.37 (need >= 108.0 MHz))`;
  seeds 1-8 = 126.65 / 131.37 / 123.11 / 124.64 / 126.68 / 124.15 / 127.81 /
  119.01 MHz (historical A2-4186 accounting above); A2-4213 final gates are
  legacy probe fit PASS 3,853/4,261 LUT, 1,513/2,880 DFF, 5/5 BSRAM, min
  109.29 MHz (seeds 114.39/128.29/114.69/116.23/109.29/116.67/117.34/116.35)
  and ring9 probe fit PASS 5,359/6,088 LUT, 2,024/2,880 DFF, 5/5 BSRAM, min
  114.46 MHz (seeds 114.46/121.05/116.50/121.05/123.85/120.77/122.84/122.26);
  all probe results carry `NON-DEPLOYABLE-PROBE` (never full-card timing
  closure; never flash). Full-card Gowin `gw_sh` Config 2/bypass signoff is
  recorded in the Config 2 section above. LUT optimization is non-blocking
  future work; investigate BSRAM reclamation before sacrificing functionality
  on A2N20v2.
- `make a2n20v2-fullcard-synth` / `synth/run_a2n20v2_ring9_gowin.sh`:
  parameterized by `A2_MB4_PROFILE`, `A2_RING_AW`, `A2_ENABLE_RASTER`, and
  `BUILD_DATETIME`; deletes only `impl/pnr` and `impl/gwsynthesis` (keeps
  Gowin process-config JSONs), inserts WPU RTL before `top.sv`, runs
  `gw_sh` `run all`, and fails closed via `check_a2n20v2_gowin_report.py`
  (real 1.9.11.03 timing/TNS + hierarchy preservation: `u_tap` BSRAM>=4 for
  `RING_AW=10` (`>=2` for 9), `u_pro` REG>0, `u_raster` BSRAM>=8 when Config 2
  raster enabled, and no `u_raster` BSRAM in `ENABLE_RASTER=0` bypass). On
  hosts without `gw_sh` it prints an explicit
  `a2n20v2-fullcard-synth: SKIP (NON-DEPLOYABLE-PROBE harness; ...)` and
  never PASS. A2-4213 real vendor `gw_sh` PASS for MB4 Config 2 (`RING_AW=10`,
  `ENABLE_RASTER=1`: 8,208 logic, 4,245 REG, **41/46 BSRAM**, 13/24 DSP,
  `clk_logic` 71.603 MHz, `clk_pixel` 44.761 MHz, `u_tap` 4 BSRAM, `u_pro`
  870 REG, `u_raster` 8 BSRAM, 0 ERROR, TNS 0.000/0) and MB4 bypass
  (`ENABLE_RASTER=0`: 7,633 logic, 4,070 REG, **33/46 BSRAM**, 0 raster BSRAM,
  `clk_logic` 58.035 MHz, `clk_pixel` 47.252 MHz, 0 ERROR, TNS 0.000/0);
  A2-4196 legacy raster runs also passed; all remain
  **NON-DEPLOYABLE-PROBE** and never flash.
- Gate (c) complete frame budgets and Gate (d) mesh-residency feasibility
  are tabulated in the integration report; raw Yosys cost probe
  `rtl/mesh_transform_feasibility_top.v` shows 1 SDPX9B BSRAM and (open
  flow) 0 DSP / 1,468 LUT1-4 / 43 ALU / 1,025 MUX2_LUT5-8 for a
  time-multiplexed fixed-point transform.
