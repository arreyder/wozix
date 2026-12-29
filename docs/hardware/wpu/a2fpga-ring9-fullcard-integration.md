# A2FPGA GitHub #69 Slice 3 — Owner-Approved RING_AW=9 Profile, HDMI Overlay, Full-Card Integration and Gates (c)/(d)

**Status: NON-DEPLOYABLE-PROBE / simulation-first.** `RING_AW=9` is the
owner-approved initial integrated GW2AR-18 profile (GH #69 comment
8186368123, 2026-12-29). Owner Option 1 for PR #199 (GH #69 comment
`8189410175`, 2026-12-29 08:50 CST) sets the integrated `coproc-ring9-pnr`
LUT ceiling to `--lut-pct 50` (`6,088` LUT1-4) **only on that target**,
while preserving `check_coproc_pnr.py`'s 35% (`4,261`) baseline on
`coproc-pnr` and all other gates (`BSRAM <= 5`, `DSP == 0`, `DFF <= 25%` /
`2,880`, all 8 seeds `>= 108.0 MHz`). Nothing here is a deployable/flashable
image: all open-source probe results remain **NON-DEPLOYABLE-PROBE**, and
A2-4196's real vendor `gw_sh` offline runs (MB4 `RING_AW=9/10`) are harness/
synthesis evidence only, **not** hardware functional qualification. **Zero
hardware flashing is authorized by this task** — separate owner approval is
required. LUT optimization is recorded as non-blocking future work;
investigate reclaiming BSRAM before sacrificing functionality on A2N20v2.

## 1. Integrated profile and new RTL

- `firmware/wpu-fpga/rtl/a2fpga_hdmi_overlay.v` — pure Verilog-2005 HDMI
  `hdmi_x[9:0]/hdmi_y[9:0]` -> guest `scan_x/scan_y/scan_vblank` mapper
  (4x integer scale, default 128x120 -> 512x480 centered at x=104..615,
  y=0..479; parameterized 160x96 -> 640x384 at x=40..679, y=48..431),
  2-clock alignment pipeline matching `a2fpga_raster` scanout, standard
  Apple II 16-color Lo-Res palette expanded RGB444 -> RGB888 `{nibble,4'h0}`,
  and exact base-video passthrough outside the window / when overlay off /
  when `ENABLE_RASTER=0`. Yosys GW2A standalone: **53 LUT total** (28 LUT2,
  13 LUT3, 12 LUT4), 52 DFF, **0 BSRAM, 0 DSP**; Verilator `-Wall` clean for
  both 128x120 and 160x96.
- `firmware/wpu-fpga/rtl/a2n20v2_coproc_shim.sv` — SystemVerilog
  full-card shim against upstream `a2bus_if.slave` / `slot_if.card`: decodes
  only Slot-4 `$C0C0-$C0CF` (A2-4196: local synchronous edge detectors
  `phi0_q`/`phi0_rise_local`/`phi0_fall_local` from raw `a2bus_if.phi0`;
  legacy `phi0_posedge`/`phi0_negedge` are NOT used because Gowin 1.9.11.03
  synthesized them to constant 0 and pruned `u_tap`/`u_pro`; read data held
  through phi0, never Slot-5 `$C0D0-$C0DF`, never MB4 `$C400-$C4FF`),
  passes Slot-4 `mb_irq_n` straight through, instantiates
  `a2fpga_coproc_top #(.RING_AW(RING_AW), .ENABLE_RASTER(ENABLE_RASTER))`
  (RING_AW=9 -> 2 BSRAM tap, RING_AW=10 -> 4 BSRAM tap; Bank 1 proactive
  predictor = 1 BSRAM; Bank 2 rasterizer = 2 BSRAM) plus the HDMI overlay.
- `firmware/wpu-fpga/rtl/coproc_ring9_overlay_pnr_top.v/.cst` — same
  4-pin package probe as Slice 2 with overlay folded into observability.
  **NON-DEPLOYABLE-PROBE**; never a card top and never flashable.
- `firmware/wpu-fpga/rtl/tb_a2fpga_hdmi_overlay.v` — integrated testbench
  proving simultaneously: exact `raster_ref` 3-frame wireframe program
  (588/1047/825 lit; **46,080/46,080 pixels bit-exact through the HDMI
  overlay**), all 16 palette entries RGB888, 4x scaled window + full
  720x480 frame passthrough, 160x96 geometry, runtime overlay disable and
  compile-time `ENABLE_RASTER=0` bypass, Bank 0 `RING_AW=9` capture
  (`ring_count=512`, 600 samples -> `overflow_count=88`, `head=88`, drained
  oldest survivor sample #88), Bank 1 proactive CRC32 `6bc53502` with
  hits/moved=33, range=415, zero drops/FIFO while frames run, and 113 MB4
  `$C400-$C4FF` writes interleaved with 230 raw samples during raster BUSY
  with zero `data_oe`/sel contention or shadow corruption.
- `firmware/wpu-fpga/rtl/mesh_transform_feasibility_top.v` — Gate (d)
  fixed-point cost probe (NON-DEPLOYABLE-PROBE; not integrated).

## 2. 8-seed open-source nextpnr sweep (`make coproc-ring9-pnr`)

`COP_RING9_SEEDS ?= 8`; integrated probe gates under Owner Option 1: LUT1-4
<= 6,088 (`--lut-pct 50` on this target only), DFF* <= 2,880, BSRAM <= 5,
DSP == 0, min Fmax >= 108.0 MHz across all 8 seeds. The legacy
`coproc-pnr` target and `check_coproc_pnr.py` default remain 35% (4,261).
All measurements are **NON-DEPLOYABLE-PROBE** open-source GW2A-18C estimates,
**not full-card a2n20v2 timing closure**.

### Production RTL vs probe instrumentation accounting

Separate Yosys 0.52 `synth_gowin` results (all outputs preserved; full-width
fold for `rdata[7:0]` and overlay RGB `[7:0]`):

| Accounting | LUT1-4 | DFF* | BSRAM | DSP | MUX2_LUT5-8 |
|---|---:|---:|---:|---:|---:|
| Production `a2fpga_coproc_top` (`RING_AW=9`, `ENABLE_RASTER=1`) | 4,739 (LUT1 1,465 / LUT2 528 / LUT3 710 / LUT4 2,036) | 1,882 | 5 (2 DPB + 1 DPX9B + 2 SDPX9B) | 0 | 1,822 |
| Production standalone `a2fpga_hdmi_overlay` | 53 (LUT2 28 / LUT3 13 / LUT4 12) | 52 | 0 | 0 | 0 |
| **Production RTL combined** | **4,792** | **1,934** | **5** | **0** | 1,822 |
| **Probe instrumentation net overhead** (combined probe - production) | **+507** | **-62** | **0** | **0** | +350 |
| **Combined `coproc_ring9_overlay_pnr_top` probe** | **5,299** (LUT1 1,642 / LUT2 473 / LUT3 1,284 / LUT4 1,900) | **1,872** | **5** | **0** | 2,172 |

Probe instrumentation overhead is net `+507` LUT / `-62` DFF: the probe adds
the LFSR/observability/pipeline registers, while the production top exports
full-width direct `pro_*`/`tap_*` observability ports whereas the original
Slice-3 probe folds only their low nibbles (the full-width `rdata[7:0]` and
overlay RGB folds are preserved via `rdata_q`/`ov_*_q`; no palette/rdata
logic is pruned).

Final Yosys 0.52 `stat` for the combined probe `coproc_ring9_overlay_pnr_top`
(all four subsystems live; no pruned BSRAMs; 10,271 cells):

| Cell class | Count | Subsystem / accounting |
|---|---:|---|
| LUT1 / LUT2 / LUT3 / LUT4 | 1,642 / 473 / 1,284 / 1,900 | **LUT1-4 total 5,299 / 6,088 Option-1 gate cap** (789 spare) |
| DFF / DFFC / DFFCE / DFFE / DFFP / DFFPE / DFFR / DFFRE / DFFS / DFFSE | 252 / 638 / 560 / 58 / 32 / 32 / 75 / 205 / 13 / 7 | **DFF* total 1,872 / 2,880 gate cap** (1,008 spare) |
| DPB | 2 | `a2fpga_raster` framebuffer `fb` (2 x 128x120 bpp double buffer) |
| DPX9B | 1 | `a2fpga_proactive` `line_lo_mem` |
| SDPX9B | 2 | `a2fpga_passive_tap` `ring_lo` + `ring_hi` (`RING_AW=9`, 512 records each) |
| BSRAM total | **5 / 5 gate cap** | 2 DPB + 1 DPX9B + 2 SDPX9B = **5** (40 classic + 5 = 45/46, 1 free) |
| DSP | **0** | no multiplier/DSP cells |
| MUX2_LUT5 / LUT6 / LUT7 / LUT8 | 1,492 / 449 / 178 / 53 | 2,172 total (probe top cells = 10,271; ALU 909) |

All four subsystems must remain observable: the probe folds the tap,
proactive and raster/HDMI-overlay outputs into `status_out[3:0]`. Earlier
`bsram=3/5` pruning came from stray undriven overlay wires folded into
`fold_raster` (Yosys folded that XOR to undef/0 and pruned the two raster
`DPB`s); the committed probe drives/folds only connected signals.

Full-width observability and timing closure (A2-4186): `fold_raster` folds
both nibbles of `ov_{r,g,b}[7:0]` (the Apple II palette lives in `[7:4]`,
`[3:0]` is `4'h0`) and `fold_tap` folds `rdata[7:4] ^ rdata[3:0]`. The probe
registers `rdata`/overlay outputs into `rdata_q`/`ov_*_q` DFFs before the XOR
fold and drives `a2_addr` directly from registered LFSR bits, preserving
100% full-width observability while breaking the engine-readback-to-XOR
critical path. The `a2fpga_proactive` register readback is a flat 118-entry
`case (reg_idx[6:0])` (identical combinational behavior, no priority
if/else subtraction chain), which cut the worst path and lifted the minimum
seed from 98.61 MHz to 119.01 MHz. No functional logic or passive-prediction
reducer was removed; all four subsystems remain live.

8-seed `nextpnr-himbaechel-gowin` sweep (`COP_RING9_SEEDS=8`, seeds 1-8):

| Seed | Fmax (MHz) |
|---:|---:|
| 1 | 126.65 |
| 2 | 131.37 |
| 3 | 123.11 |
| 4 | 124.64 |
| 5 | 126.68 |
| 6 | 124.15 |
| 7 | 127.81 |
| 8 | 119.01 |

Gate result: `coproc-pnr: fit PASS (bsram=5/5 (6 free of 46 GW2AR-18)
lut=5299/6088 dff=1872/2880)`; `coproc-pnr: timing PASS
(min=119.01 median=125.65 max=131.37 (need >= 108.0 MHz))`;
`coproc-pnr: PASS` followed by the explicit `NON-DEPLOYABLE-PROBE`
label (never full-card timing closure; never flash).

## 3. Full-card `gw_sh` synthesis harness (parameterized, fails closed)

Exact command: `make a2n20v2-fullcard-synth` (or
`sh firmware/wpu-fpga/synth/run_a2n20v2_ring9_gowin.sh`).  Environment
parameters are validated fail-closed in both shell and Tcl:

| Variable | Values / default | Meaning |
|---|---|---|
| `A2_MB4_PROFILE` | `0` stock (default), `1` MB4 | `1` overrides temporary `a2n20v2_profile.vh` to `MOCKINGBOARD=1, SUPERSPRITE=0, SUPERSERIAL=0, INSTR_DEBUG_OVERLAY=0`; `0` leaves stock upstream profile |
| `A2_RING_AW` | `9` or `10`; default `10` when `A2_MB4_PROFILE=1`, else `9` | Bank 0 passive ring depth (2 or 4 BSRAM) |
| `A2_ENABLE_RASTER` | `1` (default) or `0` | HDMI overlay raster enable |
| `BUILD_DATETIME` | 14 digits, default `20261229000000` | Writes deterministic `hdl/datetime.svh` |
| `A2N20V2_GOWIN_WORK` | default `build/a2n20v2-fullcard-ring9` | Fresh temp tree root (upstream cache is read-only) |

Prerequisites: vendor Gowin EDA `gw_sh` on PATH (with `ghdl`/`yosys-slang`
plugins used by upstream) plus read-only `upstream-cache/a2fpga_core`.
`run_a2n20v2_ring9_gowin.tcl` copies only `hdl/` and `boards/a2n20v2/` into
a fresh work tree, deletes **ONLY** `impl/pnr` and `impl/gwsynthesis`
(preserving `impl/*process_config.json` so SV parsing never regresses to
EX3863/EX3444), copies WPU RTL into `hdl/wpu_coproc/`, registers those files
in `a2n20v2.gprj` **before** `hdl/top.sv`, applies
`synth/a2n20v2_top_ring9.patch` (Slot-4 shim hookup, data mux, IRQ
pass-through; patches `COPROC_RING_AW`/`COPROC_ENABLE_RASTER` hooks),
writes `hdl/datetime.svh`, runs `env -u DISPLAY gw_sh` with
`open_project` / `set_option -top_module top` / `run all`, and feeds
`impl/pnr/a2n20v2.rpt.txt`, `impl/pnr/a2n20v2_tr_content.html`, and
`impl/gwsynthesis/a2n20v2_syn_resource.html` to
`synth/check_a2n20v2_gowin_report.py`.  The wrapper fails closed on nonzero
`gw_sh` exit, any `ERROR` line, missing reports, or checker failure; on
hosts without `gw_sh` it still prints
`a2n20v2-fullcard-synth: SKIP (NON-DEPLOYABLE-PROBE harness; gw_sh absent; ...)`
and exits 0 for portable CI.

Checker rules (`synth/check_a2n20v2_gowin_report.py`, fail-closed):

- Supports real Gowin EDA 1.9.11.03 timing HTML (flattened
  `Max Frequency Summary` rows such as
  `clk_logic 54.000(MHz) 76.625(MHz)`), explicit
  `No timing paths to get frequency of clk_hdmi!` handling combined with
  `Total Negative Slack Summary` verification (`TNS == 0.000` and 0
  endpoints for Setup and Hold; every reported TNS row must be clean), and
  retains legacy `Max frequency for clock '...': N MHz` format compatibility.
  `clk_hdmi` is reported as **unmeasured (no timed paths)**, never as a
  fabricated Fmax.
- Gates LUT4/ALU/ROM16 total <= 20,736, Register <= 15,750, BSRAM <= 46,
  DSP <= 24; `clk_logic >= 54 MHz`, `clk_pixel >= 27 MHz`, and `clk_hdmi
  >= 135 MHz` only when an actual Fmax is present.
- Parses the real Gowin hierarchy resource HTML and fails closed unless
  `u_coproc_shim` is retained, some `u_tap` row has **BSRAM >= 2**, and
  some `u_pro` row has **REG > 0** (catches the A2-4191 silent phi0 prune).
- `--selftest` includes a real 1.9.11.03 timing+PnR+hierarchy PASS fixture
  and a pruned-hierarchy negative control that MUST fail closed.

A2-4196 offline real `gw_sh` verification (MB4, `ENABLE_RASTER=1`,
`BUILD_DATETIME=20261229000000`, 0 ERROR, all TNS Setup/Hold rows
`0.000`/0 endpoints; **NON-DEPLOYABLE-PROBE**, never flash):

| Profile | Logic (LUT/ALU/ROM16 total; breakdown) | Register | BSRAM | DSP | `clk_logic` | `clk_pixel` | `u_coproc_shim` | `u_tap` child | `u_pro` |
|---|---:|---:|---:|---:|---:|---:|---|---|---|
| MB4 `RING_AW=9` | 8,048 (6,615 LUT, 1,409 ALU, 24 ROM16); SSRAM 24 | 4,226 | 33/46 (SDPB32 + pROM1) | 13/24 | 71.681 MHz | 45.783 MHz | 10 REG / 11 LUT | 167 REG / 168 ALU / 163 LUT / **2 BSRAM** | 870 REG / 234 ALU / 1,505 LUT / 8 SSRAM |
| MB4 `RING_AW=10` | 8,113 (6,676 LUT, 1,413 ALU, 24 ROM16); SSRAM 24 | 4,228 | 35/46 (SDPB34 + pROM1) | 13/24 | 76.625 MHz | 46.208 MHz | 10 REG / 12 LUT | 169 REG / 171 ALU / 176 LUT / **4 BSRAM** | 870 REG / 234 ALU / 1,500 LUT / 8 SSRAM |

Both profiles retain raster (`g_raster.u_raster`: 131 REG / 2 BSRAM) and
overlay (26 REG / 34 LUT); `clk_hdmi` has no timed paths in these reports,
so only TNS=0.000/0 is claimed (never an Fmax).  Real vendor P&R is offline
synthesis/timing evidence only, not hardware functional qualification.

## 4. Gate (c) — Complete CPU -> WPU -> CPU -> FPGA end-to-end frame cycle budget

All budgets are 65C02 cycles/frame (1,020,484 cycles/s at 1.023 MHz; 60 Hz
present period = 17,025 cycles). Geometry rows are the independent
A2-4098/A2-4106 model (CPU 80x24 fast geometry; WPU-VM end-to-end geometry
including host bus; native WPU bus-bound lower bounds in parentheses).
LoRes raster is A2-4149 fast HUD4 totals; DLoRes raster = measured
begin(22,353)+hud4(28,769)+blit(33,062)=84,184 overhead + A2-4142/4149
updated edge draw cycles (70,421 / 107,847 / 186,378). FPGA raster busy
cycles are measured in the integrated RTL (`tb_a2fpga_coproc_bank2` /
A2-4176 torus32 program): CLEAR=1,920; cube 12 edges=1,222; torus32 64
edges=1,538; mesh64 128 edges=2,542. FPGA submission is a **modeled**
65C02 budget of 40 cycles/edge (6 Slot-4 register writes x 6 cycles
LDA#imm+STA abs + 4 cycles polling), not a measured guest driver.

| Frame | CPU-only (CPU geom + CPU LoRes raster) | WPU + LoRes | WPU + DLoRes | WPU + FPGA rasterizer (complete budget) |
|---|---:|---:|---:|---:|
| cube (12 edges) | 48,495 + 68,686 = **117,181** | 2,143 + 68,686 = **70,829** | 2,143 + 154,605 = **156,748** | 2,143 geom + 480 submit + 1,920 clear + 1,222 lines = **5,765** |
| torus32 (64 edges) | 182,258 + 95,802 = **278,060** | 6,971 + 95,802 = **102,773** | 6,971 + 192,031 = **199,002** | 6,971 geom + 2,560 submit + 1,920 clear + 1,538 lines = **12,989** |
| mesh64 (128 edges) | 362,800 + 146,444 = **509,244** | 10,596 + 146,444 = **157,040** | 10,596 + 270,562 = **281,158** | 10,596 geom + 5,120 submit + 1,920 clear + 2,542 lines = **20,178** |

Implications: CPU-only LoRes is 117k-509k cycles (8.7-2.0 fps); WPU+LoRes
cuts geometry to 1-2%, giving 14.4-6.5 fps; WPU+DLoRes trades cycle cost for
Aux memory (6.5-3.6 fps). WPU+FPGA completes cube in 5,765 cycles and
torus32 in 12,989 cycles — both under the 17,025-cycle 60 Hz vblank and can
present every vblank (60 fps); mesh64's 20,178-cycle render budget exceeds
one 60 Hz period by 3,153 cycles (50.6 fps unpaced; synchronous vblank
pacing misses alternating vblanks unless submission overlaps drawing).
Even the native WPU bus-bound geometry (1,544 / 4,808 / 6,348) does not
change these conclusions for cube/torus32 and leaves mesh64 at 13,388 cycles
before line busy (15,930 cycles total including the 2,542 line-busy cycles). No measurement hinges on the probe P&R numbers.

## 5. Gate (d) — FPGA-resident mesh + matrix-only submission feasibility

Free full-card resources after the approved profile: **10 DSP blocks**,
**1 BSRAM block** (45/46 used), and **789 LUTs** under the Option-1 6,088
probe cap (production RTL combined 4,792 LUT leaves **1,296 LUTs** under
that cap); raw full-card LUT1-4 headroom is **6,877** using the probe total
(8,560 classic + 5,299 probe = 13,859 of 20,736; 7,384 raw free using the
4,792 production RTL delta: 13,352 of 20,736), and DFF headroom under the
25% cap (2,880) is **1,008** (probe 1,872; production combined 1,934 leaves
9,589 raw registers free against 4,227 classic). Fixed-point transform cost
was synthesized with Yosys 0.52 GW2A (`synth_gowin`,
`mesh_transform_feasibility_top.v`):

| Cost item (64-vertex / 128-edge mesh, matrix-only submission) | GW2AR-18 cost | Budget / headroom |
|---|---:|---|
| Resident mesh vertices 64x3 signed int8 (192 B) + edges 128x2 B (256 B) = 448 B; all four canonical meshes 816 B + 256-entry sin/cos LUT 256 B = 1,072 B | **1 BSRAM** (SDPX9B; 16,384-bit 512x32 probe = 2,048 B of 2,304 B) | exactly the **1 remaining free BSRAM** -> **46/46, 0 free**; fits, but consumes all BSRAM margin |
| 3-axis int8 vertex rotation: 6 signed 8x8 multiplies/vertex x 64 = 384 multiplies/frame; projection reciprocal multiply 64/frame; time-multiplexed 16x16 MAC | **1 DSP** if mapped to vendor DSP; Yosys open flow mapped the multiply to logic: **0 DSP**, 1,468 LUT1-4 + 43 ALU + 1,025 MUX2_LUT5-8 | DSP **1/10 free** (vendor) or **0/10** (Yosys) -> 9-10 DSP remain; **1,511 cells (1,468 LUT1-4 + 43 ALU) consume the 789-LUT probe cap headroom and exceed the Option-1 6,088 cap by 722 cells (679 LUT1-4 alone; using production 4,792 RTL: 1,296 headroom, +1,511 exceeds by 215 cells / 172 LUT1-4)**, though raw full-card 6,877 free (probe) / 7,384 (production) still fits (probe 8,560 + 5,299 + 1,511 = 15,370/20,736 = 74.1%; production 8,560 + 4,792 + 1,511 = 14,863/20,736 = 71.7%) |
| Sin/cos + mesh fetch sequencer, 16-bit accumulators, projection reciprocal | included above: 1 BSRAM + (197 LUT1 +154 LUT2+302 LUT3+815 LUT4 = 1,468 LUT1-4) + 43 ALU, 292 DFF/DFFRE in Yosys probe | exact Yosys cell counts reproducible from the one-file probe; gate-cap fit is **NO** unless multiply moves to a DSP (~600-900 LUT estimate still exceeds the 789-LUT probe cap headroom by 222-522 cells and leaves no BSRAM margin) |
| Frame protocol cost | 3 angles + viewport per frame (~16 B CPU->WPU->FPGA) vs 12/64/128*6-line command stream | submission drops from 480/2,560/5,120 cycles to ~100 cycles; FPGA transform sequencer 448 cycles/frame; still requires 1 BSRAM and DSP/LUT budget above |

Verdict: **feasible on raw GW2AR-18 resources only by spending the last
free BSRAM for resident meshes and using at least one of the 10 free DSP
blocks for the transform.** With Yosys's LUT-only multiplier the design
exceeds the Owner-approved Option-1 50% integrated LUT cap (though not raw
device LUTs) and leaves **zero BSRAM margin**; with a DSP it fits DSP/BSRAM
but even a ~600-900 LUT DSP-mapped control estimate exceeds the **789-LUT**
probe cap headroom (1,296 production headroom; 222-522 cells over the probe
cap). Under the current 5-BSRAM gate cap it is **infeasible without
reclaiming BSRAM or revising the gate cap**; direct line submission
(0 DSP, 0 extra BSRAM) remains the only profile that preserves the
1-BSRAM margin. Per Owner direction, LUT optimization is non-blocking
future work, and BSRAM reclamation should be investigated before sacrificing
functionality on A2N20v2. Full-card Gowin `gw_sh` synthesis and timing
signoff remain mandatory before any physical deployment; zero flashing.

## 6. Evidence / commands

- `make hdmi-overlay-check` — PASS: `TB_HDMI_OVERLAY PASS ops=190
  pixels=46080 frames=3 ... pro_crc=6bc53502 ...`; raster_ref cmp `frames=3
  pixels=46080 mismatches=0`; Verilator lint 128x120 + 160x96 clean; Yosys
  overlay 0 BSRAM/0 DSP.
- `make coproc-ring9-pnr` — 8-seed probe result in section 2 (probe only;
  never full-card timing closure).
- `make a2n20v2-fullcard-synth` — A2-4196 real `gw_sh` PASS for MB4
  `RING_AW=9` and `RING_AW=10` (see section 3; 0 ERROR, TNS 0.000/0,
  hierarchy `u_tap` BSRAM 2/4 and `u_pro` REG 870); still prints explicit
  SKIP on hosts without `gw_sh`.
- `make coproc-shim-check` — A2-4196 zero-legacy-strobe regression PASS
  (legacy `phi0_posedge`/`phi0_negedge` forced 0; local-edge MMIO/tap/
  proactive/raster/overlay and 0-cycle bypass all functional).
- `python3 -I -B firmware/wpu-fpga/synth/check_a2n20v2_gowin_report.py --selftest`
  — PASS (real 1.9.11.03 timing+PnR fixture + pruned-hierarchy negative
  control).
- Existing gates re-run: `raster-check`, `coproc-bank2-check`,
  `coproc-check`, `coproc-invariants`, `raster-synth`, `fullcard-timing`
  (SKIP/BLOCKED), `test/check-probe-labels.py`.
