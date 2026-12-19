# A2FPGA Passive Tap — GW2AR-18 Synthesis & Resource-Fit Probe (A2-1872, GitHub #18 Phase 3)

Status: **NON-DEPLOYABLE-PROBE** + **SYNTH + P&R/TIMING** (real
open-source flow: Yosys `synth_gowin -family gw2a` +
`nextpnr-himbaechel-gowin` 0.9-3 with the GW2A-18C chipdb) plus
**RTL-sim** lint. **No vendor P&R, no flash, no PHYSICAL.**  The probe
tops (`rtl/tap_pnr_top.v`, `rtl/coproc_pnr_top.v`) and any
`*-NON-DEPLOYABLE-PROBE.fs` are **not card firmware images** and must
never be flashed; they have no card pin constraints and no a2n20v2
integration.  Full-card integrated timing is a separate
**SKIP/BLOCKED** status (`make fullcard-timing`) while the real
`a2fpga_core` top / Gowin EDA are unavailable. `A2F_BUDGET_VERIFIED` stays **0** (it guards the v0.1
budget block, whose 64 KiB ring is infeasible); the open-source fit
baseline is recorded below and in `A2F_TAP_PAR_VERIFIED`.

## 1. Toolchain probe (2026-12-19)

| Tool | Present | Role |
|---|---|---|
| **Yosys 0.52** | **installed during A2-1872** (`apt-get install yosys`) | `synth_gowin -family gw2a` cell mapping + `stat` |
| **Verilator 5.032** | **installed during A2-1872** | strict `--lint-only -Wall` (clean, 0 warnings) |
| Icarus Verilog 12.0 | installed (A2-1862) | RTL testbenches (`make rtl-check`) |
| Gowin EDA (`gw_sh`) | absent | the vendor bitstream flow for the A2N20v2; not required for the open-source fit below |
| **nextpnr-himbaechel-gowin 0.9-3** | **installed during A2-1886** (+ `nextpnr-himbaechel-gowin-chipdb` with `chipdb-GW2A-18C.bin`) | open P&R + timing for GW2A-18C |
| **gowin_pack (apycula 0.29)** | **installed during A2-1886** | packs the routed JSON into a `.fs` bitstream (never flashed) |

Commands (from `firmware/wpu-fpga/`):

```sh
yosys -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v; \
          hierarchy -top a2fpga_tap_mmio; \
          synth_gowin -family gw2a -json build/synth/a2fpga_tap_mmio.json; stat"
verilator --lint-only -Wall rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v
```

## 2. Synthesis results (GW2A cell counts)

| Configuration | LUT1 | LUT2 | LUT3 | LUT4 | LUT total | DFF total | **BSRAM (DPX9B)** | ALU |
|---|---|---|---|---|---|---|---|---|
| `RING_AW=10` (1,024 rec, default) | 367 | 95 | 154 | 221 | **837** | **446** | **4** | yes |
| `RING_AW=10`, `-noalu` | 566 | 173 | 234 | 423 | **1,396** | 446 | **4** | mapped to LUTs |
| `RING_AW=11` (2,048 rec) | 455 | 90 | 186 | 225 | **956** | 450 | **8** | yes |

No `rPLL`, no extra clock; the design synthesizes in the single
`clk_logic` domain. `DFF total` = DFF + DFFC + DFFCE + DFFR + DFFRE.

### Headroom vs the classic a2n20v2 baseline

| Resource | Free on GW2AR-18 (A2-1862 audit) | Default tap use | Verdict |
|---|---|---|---|
| Logic (LUT4) | 12,176 | 837 (1,396 without ALU) | fits, ~7-11% |
| Register | 11,523 | 446 | fits, ~3.9% |
| **BSRAM** | **6 blocks** | **4 blocks** | fits, **2-block margin** |
| rPLL | 0 | 0 | no new clock |
| DSP | 10 | 0 | n/a |

**`RING_AW=11` is infeasible on the production part**: 8 DPX9B > 6 free
blocks. The MMIO wrapper's default of `RING_AW=10` (1,024 × 8 B = 8 KiB
= 4 blocks) is the right choice and leaves 2 blocks of margin, exactly
as the A2-1871 packing study predicted.

## 3. Design fixes forced by the probe

- **A single 64-bit-wide ring memory is not inferred as BSRAM.** The
  first `synth_gowin` run mapped the 1,024×64 ring to **62,464 DFFE**
  (and ~60k LUTs), far over budget. Splitting the record into two
  32-bit memories (`ring_lo` = addr/data/flags, `ring_hi` = timestamp)
  lets the Gowin flow infer **4 DPX9B**.
- **An asynchronous reset blocks memory inference.** The Verilog
  frontend replaced the memories with registers while the write lived in
  an `always @(posedge clk or negedge reset_n)` block. Converting the
  tap's state/memory block to a synchronous reset (and removing the
  write-through bypass on the read port) restored inference.
- **Strict Verilator lint found a functional gap:** the RTL wrapper had
  no `CTRL.STICKY_CLR` path (the C model had one). The tap gained a
  `sticky_clear` input, the wrapper drives it, and the status/`UNUSED`
  lint warnings were cleaned up. `verilator --lint-only -Wall` is now
  **clean (0 warnings)**.

## 3a. Labelling and the full-card boundary (A2-1913)

`make par-gate` and `make coproc-pnr` print
`NON-DEPLOYABLE-PROBE (standalone LFSR probe; not full-card a2fpga_core
timing; never flash)` and, when `gowin_pack` is present, write
`build/synth/tap_pnr-NON-DEPLOYABLE-PROBE.fs` /
`build/synth/coproc_pnr-NON-DEPLOYABLE-PROBE.fs`.  The
`test/check-probe-labels.py` gate fails if any probe artifact, gate or
doc loses the label (and its negative selftest proves an unlabeled
artifact/gate output is rejected).  `make fullcard-timing` emits
`SKIP/BLOCKED` (never PASS) because the integrated a2fpga_core timing
depends on the real card top and the Gowin EDA flow, neither of which is
available on this host.

## 4. P&R and timing (A2-1886, nextpnr-himbaechel-gowin)

Because the wrapper's ~110 I/O bits are internal nets behind the
a2bridge CPLD on the real card (and the QN88 package cannot expose them
anyway), the P&R probe uses `rtl/tap_pnr_top.v`: it instantiates
`a2fpga_tap_mmio` (RING_AW=10) and drives the slot window, sensed bus
pins and filter configuration from an internal LFSR, folding the live
status/readback logic into 4 output pins so nothing is pruned. Only
`clk`, `reset_n` and `status_out[3:0]` are package pins
(`rtl/tap_pnr_top.cst`, card pins clk=4/S1=88 + spare pins).

```sh
yosys -p "read_verilog rtl/a2fpga_passive_tap.v rtl/a2fpga_tap_mmio.v \
          rtl/tap_pnr_top.v; hierarchy -top tap_pnr_top; \
          synth_gowin -family gw2a -top tap_pnr_top \
          -json build/synth/tap_pnr_top.json; stat"
nextpnr-himbaechel-gowin --device GW2A-LV18QN88C8/I7 \
    --vopt family=GW2A-18C --vopt cst=rtl/tap_pnr_top.cst \
    --json build/synth/tap_pnr_top.json --write build/synth/tap_pnr.json \
    --freq 54 --timing-allow-fail --report build/synth/tap_pnr-report.json
gowin_pack -d GW2A-18C -o build/synth/tap_pnr.fs build/synth/tap_pnr.json
```

| Result | Value |
|---|---|
| **Fmax (`u_tap.clk`)** | **156.18 MHz** achieved vs **54 MHz** constraint (`clk_logic` domain) — PASS, 2.9x margin |
| Critical path | 6.40 ns (3.29 ns logic + 3.11 ns routing), ending at a `ring_head` DFFRE CE |
| Utilization | BSRAM **4/46**, DFF 404/15,552, LUT4 874/20,736, ALU 252, IOB 6/384, rPLL 0/2, BUFG 1/24 |
| Bitstream | `build/synth/tap_pnr.fs`, 6.9 MB, sha256 `5fc62f7c467ae77397075d5a395dd331db62bb6a0c13f54f133ab5ba23985f54` (packed, **never flashed**) |

The 54 MHz target is the A2FPGA `clk_logic` domain (27 MHz input × 2);
the 1 MHz-class 65C02 bus is sampled by the existing timing core, so
the achieved Fmax leaves the full bus-cycle budget untouched. This is
an **open-source mapping** of the probe top, not the vendor bitstream;
a production flash still requires Gowin EDA (or an owner-authorized
Apicula/nextpnr release process) and the card-level pin constraints.

## 5. Regression gates (A2-1886)

- `make -C firmware/wpu-fpga synth-gate` re-runs `synth_gowin` and
  fails if BSRAM > 4, LUT1-4 > 2000, DFF > 1200 or BSRAM is not
  inferred (`test/check_synth_stat.py`; measured default:
  `bsram=4/4 lut=837/2000 dff=446/1200`). It skips cleanly when yosys
  is absent.
- The parser/verdict **selftest** (`check_synth_stat.py --selftest`,
  5 cases) runs inside `make test` and needs no synthesis tool.
- `make -C firmware/wpu-fpga par-gate` re-runs the P&R probe across
  `PAR_SEEDS` (default 8) nextpnr seeds and fails if the **minimum**
  Fmax drops below `PAR_MIN_MHZ` (default 108 = 2x the 54 MHz
  constraint). Measured 8-seed sweep (identical across two runs): min
  143.47 / median 155.30 / max 162.15 MHz. It skips cleanly when
  nextpnr is absent.
- `make -C firmware/wpu-fpga parity-gate` runs the A2-1891/A2-1896 parity
  (held-out `irq-rti` trace): the committed `a2tapctl` CLI against the
  MMIO model on the host, on 65C02 under `a2emu65`, and through the RTL
  testbench. Scenario A (capacity 64, positive path) is byte-identical
  at sha256 `8e86600c…` (978 bytes); scenario B (capacity 8, overflow +
  clear-ovf + bad commands) is byte-identical at sha256 `b8ebe980…`
  (915 bytes). `rtl-check` replays both vector sets (RING_AW 6 and 3)
  through `test/run_rtl_tb.sh`, which rejects any `FAIL` line — the
  `tb_a2fpga_tap_mmio` replay was vacuous before A2-1896 (see the
  architecture doc).

## 6. What this does and does not prove

- **Proves:** the RTL maps to a small LUT/FF/BSRAM footprint that fits
  the measured free resources of the production GW2AR-18, with the ring
  consuming exactly the 4 BSRAM blocks the host model budgets.
- **Proves:** the tap logic (filter/ring/counters/drain) synthesizes to
  4 BSRAM blocks and places/routes on the GW2A-18C chipdb at
  **156 MHz** against the 54 MHz logic clock, with the ring consuming
  exactly the 4 blocks the host model budgets.
- **Does not prove:** vendor-flow equivalence, card-level pin/timing
  closure, power, or that the packed `.fs` boots real silicon. A
  production flash still requires Gowin EDA (or an owner-authorized
  Apicula/nextpnr release process) and the card-level constraints.
