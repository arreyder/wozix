# A2FPGA GitHub #69 Slice 3 — Owner-Approved RING_AW=9 Profile, HDMI Overlay, Full-Card Integration and Gates (c)/(d)

**Status: NON-DEPLOYABLE-PROBE / simulation-first.** `RING_AW=9` is the
owner-approved initial integrated GW2AR-18 profile (GH #69 comment
8186368123, 2026-12-29). Nothing here is full-card timing closure or a
deployable/flashable image; the vendor `gw_sh` flow is absent on the build
host and its harness fails closed with an explicit `SKIP`. **No hardware
flashing is authorized by this task** — separate owner approval is required.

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
  only Slot-4 `$C0C0-$C0CF` (single `phi0_posedge` strobe, read data held
  through phi0, never Slot-5 `$C0D0-$C0DF`, never MB4 `$C400-$C4FF`),
  passes Slot-4 `mb_irq_n` straight through, instantiates
  `a2fpga_coproc_top #(.RING_AW(9), .ENABLE_RASTER(1))` (Bank 0 512-record
  passive tap = 2 BSRAM; Bank 1 proactive predictor = 1 BSRAM; Bank 2
  rasterizer = 2 BSRAM) plus the HDMI overlay.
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

`COP_RING9_SEEDS ?= 8`; gates unchanged: LUT1-4 <= 4,261, DFF* <= 2,880,
BSRAM <= 5, DSP == 0, min Fmax >= 108 MHz. All measurements are
**NON-DEPLOYABLE-PROBE** open-source GW2A-18C estimates, **not full-card
a2n20v2 timing closure**.

Final Yosys 0.52 `stat` for `coproc_ring9_overlay_pnr_top` (all four
subsystems live; no pruned BSRAMs):

| Cell class | Count | Subsystem / accounting |
|---|---:|---|
| LUT1 / LUT2 / LUT3 / LUT4 | 1,246 / 361 / 817 / 1,600 | **LUT1-4 total 4,024 / 4,261 gate cap** (237 spare) |
| DFF / DFFC / DFFCE / DFFE / DFFP / DFFPE / DFFR / DFFRE / DFFS / DFFSE | 172 / 470 / 652 / 58 / 32 / 32 / 63 / 188 / 13 / 7 | **DFF* total 1,687 / 2,880 gate cap** (1,193 spare) |
| DPB | 2 | `a2fpga_raster` framebuffer `fb` (2 x 128x120 bpp double buffer) |
| DPX9B | 1 | `a2fpga_proactive` `line_lo_mem` |
| SDPX9B | 2 | `a2fpga_passive_tap` `ring_lo` + `ring_hi` (`RING_AW=9`, 512 records each) |
| BSRAM total | **5 / 5 gate cap** | 2 DPB + 1 DPX9B + 2 SDPX9B = **5** (40 classic + 5 = 45/46, 1 free) |
| DSP | **0** | no multiplier/DSP cells |
| MUX2_LUT5 / LUT6 / LUT7 / LUT8 | 1,130 / 334 / 141 / 52 | 1,657 total (integrated top cells = 8,332) |

All four subsystems must remain observable: the probe folds the tap,
proactive and raster/HDMI-overlay outputs into `status_out[3:0]`.  An earlier
`bsram=3/5` synthesis came from stray undriven overlay wires folded into
`fold_raster` (Yosys folded that XOR to undef/0 and pruned the two raster
`DPB`s); the committed probe drives/folds only connected signals, restoring
`bsram=5/5` with the raster framebuffer genuinely live.

8-seed `nextpnr-himbaechel-gowin` sweep (`COP_RING9_SEEDS=8`, seeds 1-8):

| Seed | Fmax (MHz) |
|---:|---:|
| 1 | 113.86 |
| 2 | 117.04 |
| 3 | 121.92 |
| 4 | 125.58 |
| 5 | 118.79 |
| 6 | 115.14 |
| 7 | 112.31 |
| 8 | 123.66 |

Gate result: `coproc-pnr: fit PASS (bsram=5/5 (6 free of 46 GW2AR-18)
lut=4024/4261 dff=1687/2880)`; `coproc-pnr: timing PASS
(min=112.31 median=117.92 max=125.58 (need >= 108.0 MHz))`;
`coproc-pnr: PASS` followed by the explicit `NON-DEPLOYABLE-PROBE`
label (never full-card timing closure; never flash).

## 3. Full-card `gw_sh` synthesis harness (fails closed)

Exact command: `make a2n20v2-fullcard-synth` (or
`sh firmware/wpu-fpga/synth/run_a2n20v2_ring9_gowin.sh`).

Prerequisites: vendor Gowin EDA `gw_sh` on PATH with `ghdl` for the upstream
VHDL cores and `yosys-slang` for the SystemVerilog interfaces, plus the
read-only `upstream-cache/a2fpga_core` tree and its `boards/a2n20v2` project.
`synth/run_a2n20v2_ring9_gowin.tcl` copies only `hdl/` and
`boards/a2n20v2/` into a fresh `build/a2n20v2-fullcard-ring9` temp tree
(upstream is never modified), applies `synth/a2n20v2_top_ring9.patch`
(Slot-4 shim hookup in `top.sv`, data mux, IRQ pass-through), registers the
shim/overlay RTL in `a2n20v2.gprj`, runs `open_project`/`set_option -top_module
top`/`run syn`/`run place`/`run route`/`run timing`, and calls
`synth/check_a2n20v2_gowin_report.py` on `impl/pnr/a2n20v2.rpt.txt` and the
timing report. It fails closed if reports are missing/unparseable, if
LUT > 20,736, DFF > 15,750, BSRAM > 46, DSP > 24, or if any required clock
misses its constraint (`clk_logic` 54 MHz, `clk_pixel` 27 MHz, `clk_hdmi`
135 MHz). On this host `gw_sh` is absent: the harness prints
`a2n20v2-fullcard-synth: SKIP (NON-DEPLOYABLE-PROBE harness; gw_sh absent; ...)`,
never PASS. **No full-card vendor EDA signoff was produced here.**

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

Free full-card resources after the approved profile: **10 DSP blocks** and
**1 BSRAM block** (45/46 used), plus **237 LUTs** under the 4,261 gate cap
(8,152 raw LUT1-4 free; classic baseline 8,560 + integrated 4,024 = 12,584
of 20,736). Fixed-point transform cost was synthesized with Yosys 0.52 GW2A
(`synth_gowin`, `mesh_transform_feasibility_top.v`):

| Cost item (64-vertex / 128-edge mesh, matrix-only submission) | GW2AR-18 cost | Budget / headroom |
|---|---:|---|
| Resident mesh vertices 64x3 signed int8 (192 B) + edges 128x2 B (256 B) = 448 B; all four canonical meshes 816 B + 256-entry sin/cos LUT 256 B = 1,072 B | **1 BSRAM** (SDPX9B; 16,384-bit 512x32 probe = 2,048 B of 2,304 B) | exactly the **1 remaining free BSRAM** -> **46/46, 0 free**; fits, but consumes all BSRAM margin |
| 3-axis int8 vertex rotation: 6 signed 8x8 multiplies/vertex x 64 = 384 multiplies/frame; projection reciprocal multiply 64/frame; time-multiplexed 16x16 MAC | **1 DSP** if mapped to vendor DSP; Yosys open flow mapped the multiply to logic: **0 DSP**, 1,468 LUT1-4 + 43 ALU + 1,025 MUX2_LUT5-8 | DSP **1/10 free** (vendor) or **0/10** (Yosys) -> 9-10 DSP remain; **1,511 cells (1,468 LUT1-4 + 43 ALU) consume the 237-LUT cap headroom and exceed the 35% gate cap by 1,274 cells (1,231 LUT1-4 alone)**, though raw full-card 8,152 free still fits (8,560 + 4,024 + 1,511 = 14,095/20,736 = 68.0%) |
| Sin/cos + mesh fetch sequencer, 16-bit accumulators, projection reciprocal | included above: 1 BSRAM + (197 LUT1 +154 LUT2+302 LUT3+815 LUT4 = 1,468 LUT1-4) + 43 ALU, 292 DFF/DFFRE in Yosys probe | exact Yosys cell counts reproducible from the one-file probe; gate-cap fit is **NO** unless multiply moves to a DSP (~600-900 LUT estimate still exceeds the 237-LUT cap headroom by 363-663 cells and leaves no BSRAM margin) |
| Frame protocol cost | 3 angles + viewport per frame (~16 B CPU->WPU->FPGA) vs 12/64/128*6-line command stream | submission drops from 480/2,560/5,120 cycles to ~100 cycles; FPGA transform sequencer 448 cycles/frame; still requires 1 BSRAM and DSP/LUT budget above |

Verdict: **feasible on raw GW2AR-18 resources only by spending the last
free BSRAM for resident meshes and using at least one of the 10 free DSP
blocks for the transform.** With Yosys's LUT-only multiplier the design
exceeds the conservative 35% LUT cap (though not raw device LUTs) and
leaves **zero BSRAM margin**; with a DSP it fits DSP/BSRAM but even a
~600-900 LUT DSP-mapped control estimate exceeds the **237-LUT** cap
headroom. Under the current 5-BSRAM gate cap it is **infeasible without
reclaiming BSRAM or revising the gate cap**; direct line submission
(0 DSP, 0 extra BSRAM) remains the only profile that preserves the
1-BSRAM margin.

## 6. Evidence / commands

- `make hdmi-overlay-check` — PASS: `TB_HDMI_OVERLAY PASS ops=190
  pixels=46080 frames=3 ... pro_crc=6bc53502 ...`; raster_ref cmp `frames=3
  pixels=46080 mismatches=0`; Verilator lint 128x120 + 160x96 clean; Yosys
  overlay 0 BSRAM/0 DSP.
- `make coproc-ring9-pnr` — 8-seed probe result in section 2 (probe only;
  never full-card timing closure).
- `make a2n20v2-fullcard-synth` — explicit SKIP, `gw_sh` absent.
- Existing gates re-run: `raster-check`, `coproc-bank2-check`,
  `coproc-check`, `coproc-invariants`, `raster-synth`, `fullcard-timing`
  (SKIP/BLOCKED), `test/check-probe-labels.py`.
