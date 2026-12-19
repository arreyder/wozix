# A2FPGA Passive Tap — GW2AR-18 Synthesis & Resource-Fit Probe (A2-1872, GitHub #18 Phase 3)

Status: **SYNTH** (real open-source synthesis: Yosys `synth_gowin
-family gw2a`) plus **RTL-sim** lint. **No P&R, no timing, no
bitstream, no PHYSICAL.** `A2F_BUDGET_VERIFIED` stays **0** because no
vendor placed-and-routed result exists; the numbers below are
synthesis cell counts, not a fit report.

## 1. Toolchain probe (2026-12-19)

| Tool | Present | Role |
|---|---|---|
| **Yosys 0.52** | **installed during A2-1872** (`apt-get install yosys`) | `synth_gowin -family gw2a` cell mapping + `stat` |
| **Verilator 5.032** | **installed during A2-1872** | strict `--lint-only -Wall` (clean, 0 warnings) |
| Icarus Verilog 12.0 | installed (A2-1862) | RTL testbenches (`make rtl-check`) |
| Gowin EDA (`gw_sh`) | absent | the only supported bitstream flow for the A2N20v2; required for P&R/timing |
| `nextpnr-himbaechel` 0.9-3 | apt candidate, not installed | open P&R research path; needs an Apicula chipdb + pin constraints |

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

## 4. What this does and does not prove

- **Proves:** the RTL maps to a small LUT/FF/BSRAM footprint that fits
  the measured free resources of the production GW2AR-18, with the ring
  consuming exactly the 4 BSRAM blocks the host model budgets.
- **Does not prove:** timing closure (no SDC-driven P&R), placement,
  power, or that the vendor flow produces the same mapping. A real
  bitstream still requires Gowin EDA (or a validated Apicula/nextpnr
  flow) and an owner-authorized synthesis/P&R assignment.
