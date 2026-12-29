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

## Slice 2 (A2-4138, GH #69/#93): Bank-2 raster integration & Slot-4 coexistence

**`NON-DEPLOYABLE` (simulation-first; NO bitstream deployed, ZERO flashing,
ZERO 65C02 guest/kernel bytes).**  `a2fpga_raster` is now wired into the unified
single-slot `a2fpga_coproc_top.v` as **Bank 2** (`$C0CF <- 8'h02`), with the
existing Bank 0 passive tap (reset default) and Bank 1 proactive side-port
completely unchanged.  `ENABLE_RASTER=0` is a compile-time hardware bypass:
Bank 2 writes fail closed (bank unchanged), the rasterizer is not instantiated,
and every scanout/status output is tied low (`5 BSRAM / 0 raster`, old
coproc profile).  With `ENABLE_RASTER=1` (default), Bank 2 exposes the native
A2-4116 map `0x0 CTRL, 0x1 STATUS, 0x2 ID=0x52, 0x3 CAPS=0x07, 0x4-0x7
X0/Y0/X1/Y1, 0x8 COLOR`; offsets `0x9-0xF` fail closed.  The top-level scanout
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
| `make raster-check` (`tb_a2fpga_raster.v` + `raster_ref.c`, 3 frames) | **PASS**, `frames=3 pixels=46080 mismatches=0`; PPM hashes `ddea7ea8…`, `3c09386f…`, `c635209f…`; Verilator lint OK |
| `make coproc-bank2-check` (`tb_a2fpga_coproc_bank2.v`, 3-frame program through Bank 2 of `a2fpga_coproc_top`) | **PASS**, `TB_COPROC_BANK2 PASS ops=190 pixels=46080`; `raster_ref: frames=3 pixels=46080 mismatches=0`; clear 1,920 / cube 1,222 / mesh64 2,542 busy cycles |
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

With shipping `RING_AW=10` instead of 9, the delta is LUT 3,566 / DFF 1,677 /
BSRAM **7** -> total **47/46 BSRAM (1 over device)**: does **not** fit the
documented classic baseline.  Closing that requires either `RING_AW=9`
(loses 512 tap records, 1 BSRAM free) or reclaiming 2 BSRAM elsewhere in the
full-card design; `coproc_pnr_top.v` / Bank 0/1 default behavior is untouched.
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
  119.01 MHz; all probe results carry `NON-DEPLOYABLE-PROBE` (never
  full-card timing closure; never flash). Full-card Gowin `gw_sh` synthesis
  and timing signoff remain mandatory before any physical deployment. LUT
  optimization is non-blocking future work; investigate BSRAM reclamation
  before sacrificing functionality on A2N20v2.
- `make a2n20v2-fullcard-synth` runs `synth/run_a2n20v2_ring9_gowin.sh`:
  parameterized by `A2_MB4_PROFILE`, `A2_RING_AW`, `A2_ENABLE_RASTER`, and
  `BUILD_DATETIME`; deletes only `impl/pnr` and `impl/gwsynthesis` (keeps
  Gowin process-config JSONs), inserts WPU RTL before `top.sv`, runs
  `gw_sh` `run all`, and fails closed via `check_a2n20v2_gowin_report.py`
  (real 1.9.11.03 timing/TNS + hierarchy preservation `u_tap` BSRAM>=2 /
  `u_pro` REG>0). On hosts without `gw_sh` it prints an explicit
  `a2n20v2-fullcard-synth: SKIP (NON-DEPLOYABLE-PROBE harness; ...)` and
  never PASS. A2-4196 real vendor `gw_sh` runs PASS for MB4 `RING_AW=9`
  (`u_tap` BSRAM 2) and `RING_AW=10` (`u_tap` BSRAM 4) with 0 ERROR and
  TNS 0.000/0; still **NON-DEPLOYABLE-PROBE** and never flash.
- Gate (c) complete frame budgets and Gate (d) mesh-residency feasibility
  are tabulated in the integration report; raw Yosys cost probe
  `rtl/mesh_transform_feasibility_top.v` shows 1 SDPX9B BSRAM and (open
  flow) 0 DSP / 1,468 LUT1-4 / 43 ALU / 1,025 MUX2_LUT5-8 for a
  time-multiplexed fixed-point transform.
