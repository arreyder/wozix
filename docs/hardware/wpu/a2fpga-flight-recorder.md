# A2FPGA Flight Recorder — Hardware Profiler & Crash Ring (GitHub #51)

Status: **A2-3799 implemented** — HOST model, RTL module, `a2trace
hwprofile`/`hwcrash` CLI, MAME 0.285 oracle, synthesis/P&R probe evidence.
Evidence class: **HOST** (plus optional bounded MAME smoke; no physical
FPGA flash/`/dev/ttyUSB0`, no card-top bitstream claimed).

## 1. What it adds on top of #18

The flight recorder does **not** add a second capture engine. The ring,
overflow accounting, hardware filter and passive-only safety invariant are
the #18 `a2fpga_passive_tap` / `a2f_tap_t` implementation from
[`a2fpga-bus-trace-architecture.md`](a2fpga-bus-trace-architecture.md).
A2-3799 adds two bounded layers on top of that tap:

1. **Bounded triggerable pre-event (crash) ring** — `A2F_TRIG_PRE`
   (trigger mode value `3`), available in the RTL tap, the HOST tap model,
   the #18 MMIO wrapper and the guest helper:
   - capture every filter-passing sample into the rolling ring until the
     first filter-passing trigger match;
   - capture the trigger record and then `window_events` following
     filter-passing events (`window_events = 0` freezes on the trigger);
   - freeze after the post window. Later samples are filtered
     (`filtered_out`), they never overwrite the ring and later triggers do
     not extend or re-arm it. `trigger_count` still increments on each
     filter-passing trigger match;
   - `A2F_MMIO_ST_TRIGGERED` (`0x10`) and `A2F_MMIO_ST_FROZEN` (`0x20`)
     expose the state in the #18 STATUS register; `a2f_guest_status_t`
     mirrors `triggered`/`frozen`.
   - `A2F_TRIG_WINDOW` (mode `2`) keeps its existing "trigger included"
     semantics.

2. **Profile counters over every sampled cycle** — implemented in the
   executable HOST reference model `src/a2fpga_flight_recorder.c` and in
   `rtl/a2fpga_flight_recorder.v` (layered over the tap, observing the
   same sensed pins independently of ring filter/freeze):
   - RAMWorks `$C073` bank changes (valid writes, data bit 7 clear);
   - unknown-bank writes (`$C073` data bit 7 set) and accesses to
     `$0200-$BFFF` while no valid bank identity is known;
   - slot reads/writes per slot (`$C080+16*n` I/O, `$C100+256*(n-1)`
     ROM), decoded from the sensed address;
   - 4 KiB range hits (`A15..A12`, 16 bins) for repeated address ranges;
   - CPU `RES` events (recorded, never state-clearing);
   - `$C000-$CFFF` I/O-page totals;
   - HOST-only oracle `SYNC` / instruction-fetch count.
   No bus pin is ever driven: every sensed signal in the RTL module is an
   `input wire`.

## 2. Retention, wrap and dropped-event limits

| Item | HOST model / CLI replay | RTL flight recorder |
|---|---|---|
| Ring | caller capacity up to `A2F_BUDGET_RING_RECORDS` (8192) | default `RING_AW=10` = 1024 records (8 KiB); max 4 BSRAM |
| Profile counters | `uint64_t` over the bounded trace | 16-bit, wrap modulo 2^16 (same width as #18 `stat_*`) |
| Tap `cycle_count`/`overflow_count` | 64-bit replay absolute cycle | 32-bit wrap (from #18 tap) |
| CPU `RES` | counted in `reset_events`; never clears ring/profile/PRE state | same: recorded, never clears ring/counters/PRE state |
| FPGA reset / clear | process exit / fresh init | `reset_n` (or explicit #18 `RING_RESET`) clears ring, counters and PRE state |
| Dropped events | `dropped_header + overflow_markers + dropped_events`; trace header dropped + `A2F_MARKER_OVERFLOW` markers | `overflow_count` / `overflow_sticky` (ring overwrites) + `filtered_out` (intentional filter/frozen rejects, not lost events) |
| Unknown banks | explicit `unknown_bank_writes`/`unknown_bank_accesses`; initial bank unknown unless `--initial-bank N`/`@S rwbank` is supplied | starts unknown after `reset_n`; only valid `$C073` writes make it known; an invalid write clears known state |

Attribution limits are deliberate:

- `SYNC` / instruction fetches are **never sensed on silicon** (A2-1827
  visibility matrix §3.1). The RTL has no SYNC input and reports no
  instruction-fetch or PC data. The HOST oracle path uses
  `a2f_tap_set_oracle_sync` / `--sync-source emu-oracle` and is only valid
  for an emulator trace.
- `hwprofile` reports `pc_attribution=unavailable` and an empty `top_pcs`
  unless `--sync-source emu-oracle` is supplied **and** the file contains
  SYNC records. It never infers instruction fetches from bus addresses.
- PID attribution is always `pid_attribution=unavailable`,
  `pid_attribution_reason=no-process-map`: a raw address trace has no
  process identity and no PID is ever fabricated.

## 3. CLI contracts and examples

### 3.1 `a2trace hwprofile <file.a2tr> [--json] [--top N] [--initial-bank N] [--sync-source emu-oracle]`

Exit codes follow `a2trace`: 0 ok, 2 usage, 3 I/O/file limit, 4 trace
integrity. `dropped_events` is the total trace drop count (header dropped
plus overflow markers); `samples` includes markers, `bus_events` excludes
them.

Text output (`proftest.a2tr`, MAME oracle below, `--initial-bank 0
--sync-source emu-oracle --top 6`):

```text
hwprofile file=build/flight-recorder/proftest.a2tr records=389 samples=389 bus_events=389 marker_events=0
dropped header=0 overflow_markers=0 total=0
bank initial_known=1 initial=0 final_known=1 final=0 changes=2 unknown_writes=0 unknown_accesses=0
io_page_events=103 reset_events=0 reset_retention=ring-and-counters-retained-across-cpu-res-cleared-on-fpga-reset
reset_retention_limits=CPU RES is recorded, never clears state; FPGA reset_n/clear clears ring and counters; hardware profile counters wrap at 2^16, tap cycle/overflow at 2^32; HOST replay counters are 64-bit
instruction_fetches=368 sync_source=emu-oracle pc_attribution=emu-oracle pc_attribution_reason=reliable-sync pid_attribution=unavailable pid_attribution_reason=no-process-map
slot 0 reads=1 writes=1
slot 1 reads=0 writes=0
slot 2 reads=0 writes=0
slot 3 reads=4 writes=0
slot 4 reads=80 writes=0
slot 5 reads=0 writes=0
slot 6 reads=0 writes=0
slot 7 reads=0 writes=0
hot_range 0x2000 hits=266
hot_range 0xc000 hits=103
hot_range 0xf000 hits=14
hot_range 0x0000 hits=6
top_pc 0x208d count=75
top_pc 0x2090 count=74
top_pc 0x2102 count=10
top_pc 0x2103 count=10
top_pc 0x204c count=3
top_pc 0x204f count=3
```

JSON output (same arguments plus `--json`; deterministic, no PID field):

```json
{"file":"build/flight-recorder/proftest.a2tr","records":389,"samples":389,"bus_events":389,"marker_events":0,
 "dropped_header":0,"overflow_markers":0,"dropped_events":0,
 "bank":{"initial_known":1,"initial":0,"final_known":1,"final":0,"changes":2,"unknown_writes":0,"unknown_accesses":0},
 "slot_reads":[1,0,0,4,80,0,0,0],"slot_writes":[1,0,0,0,0,0,0,0],
 "range_hits":[6,0,266,0,0,0,0,0,0,0,0,0,103,0,0,14],"hot_ranges":[{"base":"0x2000","hits":266},{"base":"0xc000","hits":103},{"base":"0xf000","hits":14},{"base":"0x0000","hits":6}],
 "io_page_events":103,"reset_events":0,"reset_retention":"ring-and-counters-retained-across-cpu-res-cleared-on-fpga-reset","reset_retention_limits":"CPU RES is recorded, never clears state; FPGA reset_n/clear clears ring and counters; hardware profile counters wrap at 2^16, tap cycle/overflow at 2^32; HOST replay counters are 64-bit",
 "instruction_fetches":368,"pc_attribution":"emu-oracle","pc_attribution_reason":"reliable-sync","pid_attribution":"unavailable","pid_attribution_reason":"no-process-map",
 "top_pcs":[{"pc":"0x208d","count":75},{"pc":"0x2090","count":74},{"pc":"0x2102","count":10},{"pc":"0x2103","count":10},{"pc":"0x204c","count":3},{"pc":"0x204f","count":3}]}
```

### 3.2 `a2trace hwcrash <file.a2tr> [--json] [--before N] [--after N] [--initial-bank N] [--trigger-addr HEX] [--trigger-rw read|write|any] [--trigger-mask HEX] [--trigger-value HEX]`

Default trigger is the first IRQ-flagged event. Exit code is 0 when a
trigger is found, 1 for `verdict=no-trigger` (e.g. a rolling capture
without the trigger), 2 usage, 3 I/O or file limit, 4 integrity. The
window is bounded by the trace record count; `dropped_events` reports
trace drops that could hide a trigger. `tags` decodes raw event flags;
`sync` in an emulator-oracle trace is not a hardware-sensed signal.

Text output (`--initial-bank 0 --before 2 --after 2`):

```text
hwcrash file=build/flight-recorder/proftest.a2tr verdict=triggered records=389 trigger_index=263 trigger_abs_cycle=930 trigger_addr=0xc3fa trigger_data=0x2c trigger_flags=0x16 before=2 after=2 dropped_events=0 unknown_bank_accesses=0 reset_events=0
crash index=261 abs=920 delta=4 addr=0x2090 data=0xf0 flags=0x02 tags=sync
crash index=262 abs=923 delta=3 addr=0x208d data=0xad flags=0x02 tags=sync
crash index=263 abs=930 delta=7 addr=0xc3fa data=0x2c flags=0x16 tags=sync,irq,iosel
crash index=264 abs=930 delta=0 addr=0xc015 data=0x00 flags=0x10 tags=iosel
crash index=265 abs=934 delta=4 addr=0xc3fd data=0x8d flags=0x12 tags=sync,iosel
```

JSON output (same arguments plus `--json`):

```json
{"file":"build/flight-recorder/proftest.a2tr","verdict":"triggered","records":389,"trigger_index":263,"trigger_abs_cycle":930,"before":2,"after":2,"dropped_events":0,"unknown_bank_accesses":0,"reset_events":0,
 "window":[{"index":261,"abs_cycle":920,"delta_cycles":4,"address":"0x2090","data":"0xf0","flags":"0x02","tags":"sync"},{"index":262,"abs_cycle":923,"delta_cycles":3,"address":"0x208d","data":"0xad","flags":"0x02","tags":"sync"},{"index":263,"abs_cycle":930,"delta_cycles":7,"address":"0xc3fa","data":"0x2c","flags":"0x16","tags":"sync,irq,iosel"},{"index":264,"abs_cycle":930,"delta_cycles":0,"address":"0xc015","data":"0x00","flags":"0x10","tags":"iosel"},{"index":265,"abs_cycle":934,"delta_cycles":4,"address":"0xc3fd","data":"0x8d","flags":"0x12","tags":"sync,iosel"}]}
```

Address/RW trigger example for the first RAMWorks bank write in the same
trace:

```sh
a2trace hwcrash build/flight-recorder/proftest.a2tr --json \
    --initial-bank 0 --trigger-addr 0xC073 --trigger-rw write \
    --before 1 --after 1
```

## 4. MAME 0.285 oracle

`test/mame_trace_to_a2tr.py` converts the retained MAME trace
`internal/prof/testdata/proftest.trace` (one opcode line per instruction
plus `@R`/`@W` watchpoints and one `(interrupted ...)` annotation) into a
strict `a2trace_v1` file:

```sh
cd firmware/wpu-fpga
python3 -I -B test/mame_trace_to_a2tr.py \
    ../../internal/prof/testdata/proftest.trace \
    build/flight-recorder/proftest.a2tr
./build/a2trace verify build/flight-recorder/proftest.a2tr
# verdict=ok ... records=389 ...
./build/a2trace hwprofile build/flight-recorder/proftest.a2tr \
    --initial-bank 0 --sync-source emu-oracle --top 6
./build/a2trace hwcrash build/flight-recorder/proftest.a2tr \
    --initial-bank 0 --before 2 --after 2
```

The converter marks opcode lines with `A2F_FLAG_SYNC` (MAME emulator
oracle only), maps `$C000-$CFFF` watchpoints/PCs to `IOSEL`, and attaches
`A2F_FLAG_IRQ` to the event following `(interrupted ...)`. The independent
oracle gate `test/check_flight_recorder_mame.py` recomputes every profile
field in Python from the same MAME lines and compares the CLI JSON output
(including `--sync-source` gating and the no-PID contract); `make
flight-recorder-gate` runs it together with plain/ASan reproducibility
(`test/run_flight_recorder.sh`).

## 5. RTL tests and resource/timing evidence

RTL files:

- `rtl/a2fpga_passive_tap.v` — `A2F_TRIG_PRE` state (`triggered`/`frozen`,
  `stat_seen` output added for reuse by the profile wrapper);
- `rtl/a2fpga_tap_mmio.v` — STATUS bits `0x10`/`0x20`; mode `3` accepted;
- `rtl/a2fpga_flight_recorder.v` — profile counters + tap wrapper;
- `rtl/tb_a2fpga_flight_recorder.v` — self-checking iverilog testbench;
- `rtl/flight_recorder_pnr_top.v` + `.cst` — **NON-DEPLOYABLE-PROBE**
  LFSR place-and-route/timing probe (never flash).

Gates (all HOST, run from `firmware/wpu-fpga`):

```sh
make test
make test-asan
make tap-gate             # #18 gate + flight-recorder-gate + flight-recorder-synth
make rtl-check            # includes tb_a2fpga_flight_recorder + PRE MMIO vectors
make synth-gate           # #18 tap_mmio budget unchanged (4 BSRAM / 2000 LUT / 1200 DFF; measured 773 LUT / 470 DFF after PRE state)
make flight-recorder-pnr  # 3-seed nextpnr NON-DEPLOYABLE-PROBE fit/timing
```

Measured on this implementation (`yosys 0.52` `synth_gowin -family gw2a`,
`nextpnr-himbaechel-gowin` GW2A-LV18QN88C8/I7):

| Build | BSRAM (DPX9B) | LUT1..4 | DFF* | Budget |
|---|---:|---:|---:|---|
| `a2fpga_flight_recorder` (`RING_AW=10`) | 4 / 6 free | 2093 | 888 | BSRAM ≤ 4; DFF ≤ 1200; **justified** LUT ≤ 2200 |
| `flight_recorder_pnr_top` probe (`RING_AW=10`) | 4 / 6 free | 1999 | 936 | BSRAM ≤ 4, LUT ≤ 2000, DFF ≤ 1200 (#18 budget) |

The LUT budget is adjusted from 2000 to 2200 **only for the
flight-recorder wrapper** because it adds 32 × 16-bit profile counters
(512 FFs) over the #18 tap; 2093 LUT is 17.2% of the 12,176 free
A2N20v2 LUT4 and well inside the coproc P&R gate (≤ 35% free = 4,261).
`test/check_synth_stat.py` defaults stay 4/2000/1200 for #18; the
flight target passes `--lut-max 2200` explicitly and the probe passes the
unadjusted #18 budget. The 3-seed probe timing sweep passed
fit/timing (`min=121.82`, `median=128.80`, `max=132.75 MHz`, gate
≥108 MHz = 2× the 54 MHz `clk_logic` constraint). This is a standalone
probe, **not** full-card `a2fpga_core` timing signoff and not flashable.
