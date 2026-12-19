# A2FPGA `bulkio` / DMA & 80-Column Blit Accelerator — Specification v1.0

Status: **HOST model complete (`A2-1652`), RTL unimplemented.** The register
map below is shared by the executable model
(`firmware/wpu-fpga/include/a2fpga_bulkio.h`,
`src/a2fpga_bulkio.c`), its unit tests (`test/test_a2fpga_bulkio.c`) and
the matched cycle benchmark (`test/bench_bulkio_ab.c`).

Target: `lc.main:copy` — the single stable #1 65C02 hotspot at **18.50 %**
of the A2-1631 live profile (11,343 calls, **1,613 cycles/call** for a
mean ~120 B; A2-1618/A2-1631). Replacing that routine with a hardware
copy engine is worth **~9–11 M cycles** over those workloads — more than
every tool-local candidate combined (`docs/architecture/coproc-offload-plan.md` §3.1).

## 1. Place in the system

The A2FPGA Multicard sits in **connector 7** and answers the *logical*
slot-4 I/O window `$C0C0–$C0CF` (the same connector-7-answers-slot-4
arrangement as its virtual Mockingboard at `$C4xx`,
`docs/hardware/maux-deployment.md` §3). The 16-byte window carries a
descriptor register file plus status readbacks. Nothing else in the
slot-4 range is used by maux.

The engine shares the card with the passive bus-trace tap
(`docs/hardware/wpu/a2fpga-bus-trace-architecture.md`, A2-1559). The tap
is sense-only and remains untouched by this spec; the two functions are
mutually exclusive in the 10 k-LUT reference device (§8).

## 2. Register map (write / read pairs)

`$C0C0` is the only dual-purpose address; every other odd address reads
back identity or counters.

| addr | W (CPU → card) | R (card → CPU) |
|---|---|---|
| `$C0C0` | `CTRL` (below) | `STATUS` (below) |
| `$C0C1` | `SRC_LO` | `ID` = `$B1` ("bulk-I/O") |
| `$C0C2` | `SRC_HI` | `VER` = `$10` (v1.0) |
| `$C0C3` | `DST_LO` | `CAPS` = `$7F` |
| `$C0C4` | `DST_HI` | `MOVED_LO` |
| `$C0C5` | `LEN_LO` | `MOVED_HI` |
| `$C0C6` | `LEN_HI` | `ERRCODE` |
| `$C0C7` | `PAT` (fill byte / scroll space byte) | 0 |
| `$C0C8` | `MODE` (below) | latched `MODE` |
| `$C0C9` | `ROW` (scroll rows−1; 0 or 23) | latched `ROW` |
| `$C0CA` | `STRIDE` (scroll row bytes; 0 or 40) | latched `STRIDE` |
| `$C0CB` | `IRQ_ACK` (write 1 clears) | `IRQ` state (0/1) |
| `$C0CC–$C0CF` | reserved (A2-1656: streaming-reducer side-port) | 0 |

**`CTRL`** — `START` `$01`, `ABORT` `$02`, `IRQ_EN` `$04`, `LC_EN`
`$08` (caller proves the LC is mapped and write-enabled), `OVL_SAFE`
`$10`; bits 7–5 reserved. All register writes are ignored while `BUSY`
except `ABORT`.

**`STATUS`** — `BUSY` `$01`, `DONE` `$02`, `ERR` `$04`, `CLAMP` `$08`,
`OVL` `$10`, `IRQ` `$20`, `ABORTED` `$40`.

**`ERRCODE`** — 1 `MODE`, 2 `LEN`, 3 `RANGE`, 4 `LC`, 5 `OVL`,
6 `GEOM`. Every refusal is decided at `START`, before the first bus
cycle: **no partial output** (parse-time rejection, the A2-1610 rule).
A refused command sets `DONE|ERR` immediately (plus `IRQ` when enabled)
so a poll loop always terminates.

**`MODE`** — bits 1:0 op (`0` copy, `1` fill, `2` scroll, `3` reserved);
`SRC_AUX` `$04`, `DST_AUX` `$08` (Main=0 / Aux=1); `SRC_LC` `$10`,
`DST_LC` `$20` (LC RAM `$D000–$DFFF`); `LC_BANK2` `$40` (0 = bank 1);
`PAGE2` `$80` (scroll page: 0 = `$0400`, 1 = `$0800`). `PAGE2` is
rejected on copy/fill, and `SRC_LC|DST_LC` on scroll.

**`CAPS`** = `COPY|FILL|SCROLL|AUX|LC|IRQ|OVL` = `$7F`.

## 3. Commands

### 3.1 copy — `SRC → DST`, `LEN` bytes

Main/Aux operands are `$0200–$BFFF`; the LC operands are `$D000–$DFFF`.
`LEN = 0` is `ERR_LEN`. The transfer is clamped to the operand space end
(`CLAMP`, effective length `MOVED`). Ranges that intersect the I/O page
`$C000–$C0FF` or the ROM area `$E000+` are `ERR_RANGE` — the engine never
touches them.

Overlap is refused (`ERR_OVL`, no bytes moved) unless `OVL_SAFE` is set;
with `OVL_SAFE` the engine moves back-to-front when `DST > SRC` in the
same space, i.e. exact `memmove` semantics. Different spaces cannot
overlap.

### 3.2 fill — `PAT` → `DST`, `LEN` bytes

Same range/clamp rules; the source descriptor is don't-care (a fill is
never rejected for a bad `SRC`). One write cycle per byte.

### 3.3 scroll — 80-column text page, one line

`MODE=SCROLL`, `PAGE2` selects `$0400`/`$0800`, `ROW` must be 0 or 23
(`rows−1`) and `STRIDE` 0 or 40; anything else is `ERR_GEOM`. The engine
walks the real //e text geometry — three 40-byte rows per 128-byte
block, i.e. row start `base + (r&7)·$80 + (r>>3)·$28` — and for each of
rows 0…22 copies row `r+1` onto row `r` in **both** Main and Aux, then
fills the last row (both banks) with `PAT` (the caller passes `$A0`).
23·40·2 = 1,840 bytes moved + 80 bytes filled = 1,920 destination bytes.
`LEN`/`SRC`/`DST` are ignored; the screen holes between the 40-byte rows
are untouched.

## 4. Bus, RAM and IRQ safety rules

The engine is a bus master that sees logical addresses; the //e MMU
still applies the softswitches to its cycles, exactly as it does to the
CPU's. The rules below are what make that safe (and are what the kernel's
own `bulkio.s`/`bankcopy.s` already do in software):

1. **Switch choreography.** At `START` the engine reads `RDRAMRD`
   (`$C013`), `RDRAMWRT` (`$C014`) and `RD80STORE` (`$C018`), saves bit 7
   of each, then forces 80STORE off by writing `$C000`. Before each burst
   it writes `$C002/$C003` (RAMRD) and `$C004/$C005` (RAMWRT) to the
   space the current byte needs, and at `DONE` it restores the exact
   saved state (`$C000` off is only re-armed via `$C001` when it was on).
2. **The I/O page is never an operand and never an engine read except
   the five switch addresses above.** The address filter rejects
   `$C000–$C0FF` and `$E000+` at `START`; a unit test audits every bus
   access of every command class for this.
3. **The waiting CPU must execute from `$D000–$FFFF` (LC/ROM) while
   `BUSY`.** RAMRD/RAMWRT are engine-owned during a command, so a poll
   loop in Main RAM would fetch the wrong bank. This mirrors the kernel:
   `lc.main:copy` itself lives in the LC (`$E0xx`), and its IRQ shim
   (`BULK_MODE`, `irq`/`irq_return` in `os/maux/direct/bulkio.s`) reads
   `BULK_MODE` and clears RAMRD/RAMWRT at the vector entry before any
   main-context code runs. `a2f_bulkio_wait_region_ok()` encodes the rule
   and the unit test proves the rejection of a Main-RAM region.
4. **The engine never touches the Language Card switches**
   (`$C080–$C08F`). An LC operand requires `LC_EN` (the caller's proof
   that the LC is write-enabled; the //e cannot read write-enable back)
   and the declared bank must equal the live `RDLCBANK2` (`$C011`) —
   otherwise `ERR_LC` at the save phase, before any byte moves. Bank
   switching under a running caller is therefore impossible.
5. **Bursts are bounded** (`A2F_BULKIO_BURST_BYTES = 64`), so an IRQ is
   deferred by at most one burst plus the grant turnaround; the
   arbitration yields between bursts and never holds the bus across a
   vector fetch. The CPU clock is stretched only while the engine
   consumes a bus cycle.
6. **No DMA of ZP/stack/heap by convention:** the operand window starts
   at `$0200`; the driver must not point a command at live CPU state it
   will use before `DONE`.
7. **Arbitration model.** The engine requests one cycle at a time
   through the card's slot-7 DMA grant; each grant is one PHI2 bus
   cycle. Video steals PHI1 and the engine never issues there. Items
   that need bench confirmation: the exact grant latency, whether the
   //e IOU grants on a PHI2 boundary as modeled, and the 80STORE write
   behaviour (`$C000`/`$C001`) on the physical board — all three are
   marked `[bench]` and do not change the register or command contract.

## 5. Cycle model

One cycle = one PHI2 bus cycle at 1.023 MHz. Every constant is named in
`a2fpga_bulkio.h`; the model's `a2f_bulkio_predict()` is the exact
closed-form of the executed engine.

| item | cycles |
|---|---:|
| `START` write → first action (`T_CMD`) | 10 |
| status save (`T_STATUS_SAVE`) | 3 (+1 when an LC operand needs `$C011`) |
| force 80STORE off | 1 |
| per granted burst (`T_BURST` per 64 bytes) | 4 |
| per byte, copy | 2 (read + write) |
| per byte, fill / scroll fill | 1 |
| per RAMRD/RAMWRT change (`T_SWITCH`) | 1 |
| restore switches | ≤3 |
| `DONE` visible (`T_DONE`) | 6 |

Copy of `n` bytes main→main from the steady Main state:
`C(n) = 10+3+1 + 4·⌈n/64⌉ + 2n + 6`. The A2-1631 plan's "200 setup +
3 cyc/B" was a pre-model estimate; the exact engine is **~2 cyc/B with a
21-cycle engine fixed cost**.

## 6. Measured A/B (matched, bit-for-bit)

`make -C firmware/wpu-fpga bench` runs the kernel-shape copy loop (the
instructions and addressing modes of `bulkio.s`, self-modifying operand
patches included) on the vendored vrEmu6502 core against the engine
model driven by a real 65C02 MMIO driver (`LDA`/`STA` absolute setup,
`LDA $C0C0`/`AND`/`BNE` poll from the LC). The full Main+Aux images must
match; the a2emu65 cross-check runs the same 256 B copy image through
the external tool and requires the **same cycle total** (3,743 = 3,743).

| op | n | 65C02 SW | engine wall | CPU setup+poll | engine | speedup |
|---|---:|---:|---:|---:|---:|---:|
| copy M→A | 16 | 390 | 164 | 105 | 59 | 2.38× |
| copy M→A | 64 | 1,110 | 260 | 105 | 155 | 4.27× |
| copy M→A | 120 | 1,950 | 376 | 105 | 271 | 5.19× |
| copy M→A | 256 | 3,741 | 656 | 105 | 551 | 5.70× |
| copy M→A | 512 | 7,345 | 1,184 | 105 | 1,079 | 6.20× |
| copy M→A | 1024 | 14,553 | 2,240 | 105 | 2,135 | 6.50× |
| copy M→A | 4096 | 57,801 | 8,576 | 105 | 8,471 | 6.74× |
| copy A→M | 120 | 1,952 | 376 | 105 | 271 | 5.19× |
| fill Main | 64 | 734 | 194 | 105 | 89 | 3.78× |
| fill Main | 1024 | 10,383 | 1,214 | 105 | 1,109 | 8.55× |
| fill Aux | 256 | 2,664 | 400 | 105 | 295 | 6.66× |
| scroll 80−24 rows | 1920 B | 28,575 | 4,100 | 105 | 3,995 | 6.97× |

Affine fits (the two extreme sizes; full JSON in the bench output):

* **copy**: SW `14.07 cyc/B + 165`, engine `2.06 cyc/B + 131` → the
  engine's fixed cost is already lower, so **every size ≥ 1 byte wins**.
  Break-even `N* = max(0, (131−165)/12.01) = 0`.
* **fill**: SW `10.05 cyc/B + 91`, engine `1.06 cyc/B + 126` →
  **N\* = 3.9 B**.
* **scroll**: fixed size, 6.97× (28,575 → 4,100).

Sensitivity, because the live kernel is slightly better than the
reconstruction: the A2-1631 profile measured **1,613 cycles/call at
~120 B** for the real `lc.main:copy` (13.44 cyc/B if taken as a pure
slope). Against that most favourable reading the break-even is still
`(131 − 0)/11.4 ≈ **12 B**` — every realistic call (mean ~120 B) wins by
2×–5×.

## 7. Capability discovery and the software fallback

* The card is probed by three reads: `ID` = `$B1`, `VER` = `$10`,
  `CAPS` = `$7F`. A stock machine floats the bus (or reads the slot-4
  "no device" pattern) and fails the ID check.
* The kernel-side proposal is a `SYS_KSTAT` capability bit (the A2-1607
  convention) alongside the slot signature, so a driver can decide
  without touching the card.
* **Fallback is zero-cost**: the existing routine stays exactly as it is
  (`jsr copy` in `os/maux/direct/bulkio.s`). The offload path is an
  if/else around it; when the probe fails or
  `maux_offload_enabled()` is 0 (`WOZIX_NO_OFFLOAD=1` /
  `WOZIX_OFFLOAD=0`, A2-1645) the SW routine runs with the same
  registers and restores the same state.
* The model exposes `a2f_bulkio_enabled(present, no_offload)` and the
  software oracles `a2f_bulkio_sw_copy/fill/scroll` used as the
  bit-for-bit equivalence reference.

## 8. Fabric budget

The A2FPGA reference device is the existing "small FPGA" assume of
`include/a2fpga_trace.h` (`A2F_BUDGET_FABRIC_LUT = 10,000`). The
bulk-I/O core adds an address-generator pair, the space/overlap/range
decoders, the switch FSM and a 64×8 FIFO:

| block | LUT | FF |
|---|---:|---:|
| HD Video (existing) | 3,500 | — |
| virtual Mockingboard (existing) | 1,500 | — |
| bulk-I/O engine (`A2F_BUDGET_BULKIO_LUT`/`_FF`) | 2,900 | 2,100 |
| passive bus trace (A2-1559) | 2,500 | — |

`a2f_budget_plan_check()` is the config-guarded gate:

* video + Mockingboard + bulk-I/O = **7,900 ≤ 10,000 — ships**;
* adding the passive trace = **10,400 > 10,000 — the two functions are
  mutually exclusive in the reference device** (hence the plan's
  phrase "the DMA copy/fill/scroll engine is the single largest win");
* a 12 k-LUT device fits both (checked in the unit test; `[bench]` to
  confirm the physical device and any real LUT report).

## 9. Integration path (P1-COPROC-OFFLOAD-5)

1. RTL the engine against §5 and re-run `make bench`: the register and
   command contract is the executable model, so the RTL is done when the
   real card matches the model's byte plan and stays inside one burst per
   IRQ window.
2. Kernel hook (separate assignment, still 0 kernel bytes for this
   spec): in `bulkio.s`, replace the `jsr copy` entry with a probe of
   `$C0C1/$C0C3` plus the `SYS_KSTAT` bit; program `SRC/DST/LEN/MODE`,
   `START`, then poll `STATUS` from the LC. `vfs_copy`'s direction
   (`X=0/2`) maps directly onto `SRC_AUX|DST_AUX`.
3. Keep `copy` as the fallback and keep the IRQ shim: the engine's
   switch state is restored at `DONE`, so the existing `BULK_MODE`
   handler needs no change; the only new rule is that the poll loop must
   be LC-resident (it already is).
4. Physical qualification (agent-6 / owner): `[bench]` the grant
   latency, PHI2 placement and 80STORE behaviour, then measure the
   `lc.main:copy` share of a Drive-4 workload before/after.

## 10. Evidence

* Model + tests: `firmware/wpu-fpga/{include,src}/a2fpga_bulkio.*`,
  `test/test_a2fpga_bulkio.c` (415 checks, plain + ASan/UBSan).
* A/B benchmark: `test/bench_bulkio_ab.c`,
  `test/run_bulkio_bench.sh` (reproducible ×2, a2emu65 cross-check).
* Live profile basis: `docs/architecture/coproc-offload-plan.md` §2/§3.1
  (A2-1618/A2-1631), `benchmarks/bin-hotspot-map.{json,md}`.
* Baseline source: `os/maux/direct/bulkio.s` (`lc.main:copy`), switch
  contract `third_party/src/maux-patched/inc/mm.hw.equ`.
