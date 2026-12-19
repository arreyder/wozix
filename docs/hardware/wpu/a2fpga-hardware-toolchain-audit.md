# A2FPGA Hardware & Toolchain Audit + Verified Fabric Headroom (GitHub #18)

Status: **HOST audit, A2-1862.** Evidence class: **HOST / MODEL / RTL-sim**
(iverilog testbenches) — explicitly **no SYNTH and no PHYSICAL** evidence
in this document. The utilization table is a real synthesis report of the
*existing* firmware baseline, not of the new tap.

Sources: the ReActiveMicro A2FPGA wiki (board identity), the
`a2fpga_core` repository (`boards/a2n20v2/`, `docs/boards.md`,
`docs/getting-started.md`, and the committed PnR report
`boards/a2n20v2/impl/pnr/a2n20v2.rpt.txt`), and this repo's
`docs/hardware/target-config.md` / `docs/references/INDEX.md`.

## 1. Board, part, and firmware baseline

| Item | Value |
|---|---|
| Card | ReActiveMicro **A2FPGA Multicard**, model **A2N20v2** (wiki "A2N20 v2.0"), stable production |
| FPGA module | Sipeed **Tang Nano 20K** (soldered module) |
| FPGA | **Gowin GW2AR-LV18QN88C8/I7** (`GW2AR-18`, device version C, 88-pin QN88) |
| Bus bridge | 100-pin "a2bridge" CPLD captures/level-shifts all II/IIe/IIgs bus signals (incl. `M2SEL`/`M2B0`) |
| Outputs | HDMI 720×480 (TMDS), Apple speaker audio over HDMI |
| Firmware baseline | `a2fpga_core` **a2n20v2** classic build: HDMI video + virtual Mockingboard + SuperSprite/EZ-Color TMS9918a + Super Serial Card over USB; release assets `a2n20v2-08-17-2024-{DEFAULT,NOSPRITE7,VIDEO-ONLY}.fs`; repo reference latest release tag 12-14-2024 |
| Lab placement | slot 7 (target-config); virtual slot-4 Mockingboard answered from connector 7; physical slot 4 stays empty; does not pass INT/DMA daisy chains |
| Programming | `openFPGALoader -b tangnano20k -f a2n20v2.fs` (or Gowin IDE) |

Other boards in the same core tree (not the lab's card): `a2mega`
(GW5AT-60K/138K, DDR3, 1080p DP), `a2p25` (GW5A-25K, HyperRAM), and
deprecated `a2n9`/`a2n20v1`. The passive tap design below targets the
production **GW2AR-18**; the other parts have different (larger) fabric
and memory and are not the baseline.

## 2. Verified fabric headroom (classic a2n20v2 PnR report)

Real report: Gowin **V1.9.12.01**, PnR **2026-08-08**, part
`GW2AR-LV18QN88C8/I7`, top `top`, file
`boards/a2n20v2/impl/pnr/a2n20v2.rpt.txt` (§3 Resource Usage Summary).

| Resource | Used | Total | Free | Utilization |
|---|---|---|---|---|
| Logic (LUT4) | 8,560 | 20,736 | **12,176** | 42% |
| Register | 4,227 | 15,750 | **11,523** | 27% |
| BSRAM | 40 | 46 | **6 blocks = 108 Kbit = 13.5 KiB** | 87% |
| DSP | 14 | 24 | 10 | 59% |
| SSRAM (RAM16) | 145 | — | — | — |
| IOLOGIC | 6 | 121 | — | 5% |
| rPLL | 2 | 2 | **0** | 100% |
| Long-wire clock (LW) | 8 | 8 | **0** | 100% |

Clock constraints (`a2n20v2.sdc`): input `clk` **27.0 MHz**
(period 37.037 ns) → PLL `clk_logic` **54 MHz** (`clk`×2), `clk_pixel`
27 MHz, `clk_hdmi` 135 MHz. The tap must live in the existing
`clk_logic` domain: both rPLLs and all long-wire clock resources are
already consumed, so the design may not add a PLL or a new global clock.

For contrast, the `a2n20v2-Enhanced` build of the same FPGA (committed
`pnr_totals` snapshot, 2026-10-23/25) uses
**Logic 13,650/20,736 (66%)**, CLS 8,875/10,368 (86%),
Register 7,161/15,915 (45%) and **BSRAM 46/46 (100%)** — zero BSRAM
headroom. Any tap ring must be budgeted against the **classic** build.

### 2.1 Verdict for the passive tap (A2-1862)

- **LUT/FF**: the v0.1 estimate (2,500 LUT / 1,200 FF) fits the measured
  free 12,176 LUT / 11,523 registers with margin. No issue.
- **BSRAM is the binding constraint.** The v0.1 budget of an 8,192-record
  ring (64 KiB) needs 64 KiB / 2,304 B ≈ **28.4 BSRAM blocks**, but only
  **6 blocks (13.5 KiB)** are free in the classic build and **0** in the
  Enhanced build. The largest 8-byte-record ring the free BSRAM can hold
  is **1,728 records (13.5 KiB)**. The model now exposes this as
  `A2F_TAP_RING_RECORDS_MAX` with `a2f_device_headroom_check()`, and the
  RTL default (`RING_AW=11`, 2,048) is deliberately above the cap so a
  fit check is possible; a real bitstream must instantiate ≤ 1,728.
- **Timing**: no new clock; the sample strobe comes from the existing
  bus-timing core in the `clk_logic` (54 MHz) domain. A 1 MHz-class bus
  cycle is 54 logic clocks, so the filter/ring datapath has ample slack;
  the RTL still needs an SDC path constraint and a real PnR to claim it.
- `A2F_BUDGET_VERIFIED` stays **0**: nothing in this task was
  synthesized. `A2F_DEVICE_BASELINE_VERIFIED` is **1** and refers only
  to the committed report above.

## 3. Toolchain on this Linux host

Checked 2026-12-19 with `command -v` and `apt-cache policy`:

| Tool | Needed for | Present? | Minimal package / source |
|---|---|---|---|
| **iverilog 12.0-3** | RTL simulation (`rtl/tb_a2fpga_*.v`) | **YES — installed during A2-1862** | `apt-get install iverilog` (Ubuntu 24.04 archive) |
| Gowin EDA (`gw_sh`) | **the only supported synthesis/P&R flow for the A2N20v2** | no | vendor download; **Education edition builds every board, no license**; V1.9.12.01 produced the baseline report |
| openFPGALoader | flashing a bitstream to the Tang Nano 20K | no | `apt-get install openfpgaloader` (or upstream release); `-b tangnano20k` |
| verilator 5.032-1 | alternative lint/simulation | no (apt candidate) | `apt-get install verilator` |
| yosys 0.52-2 | open-source synthesis | no (apt candidate) | `apt-get install yosys` |
| ghdl 5.0.1 | VHDL simulation (the core has VHDL modules) | no (apt candidate) | `apt-get install ghdl` |
| nextpnr-ice40 0.9-3 | iCE40 P&R (not this part) | no (apt candidate) | `apt-get install nextpnr-ice40` |

Exact **minimal** sets:

- **Simulation only (HOST)**: `iverilog` (installed) — enough for the
  machine-checked RTL handoff testbenches, no license.
- **Bitstream (SYNTH)**: Gowin EDA (Education) + `openFPGALoader`; the
  core builds with `tools/build.sh a2n20v2 syn` (synthesis smoke) and
  `tools/build.sh a2n20v2 pnr`. This is the only flow with a committed
  production report for this part.
- **Open-source alternative (research)**: Yosys + Apicula (`apycula`,
  `gowin_pack`) + nextpnr-himbaechel for GW2AR-18 — not installed and
  not used by the production core; treat any numbers from it as
  non-normative.

No `/dev/ttyUSB0` was touched and no card was flashed in this task.

## 4. Reproducing the headroom check

```sh
# HOST model: device baseline arithmetic + ring cap
make -C firmware/wpu-fpga test           # includes test_a2fpga_passive_tap
make -C firmware/wpu-fpga tap-gate       # + reproducibility/corpus/a2emu65
make -C firmware/wpu-fpga rtl-check      # + iverilog testbenches
```

The committed PnR report is the external input; it is not vendored into
this repo. To refresh it, fetch
`a2fpga_core/boards/a2n20v2/impl/pnr/a2n20v2.rpt.txt` and re-read §3.
