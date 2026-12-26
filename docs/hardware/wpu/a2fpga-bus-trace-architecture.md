# A2FPGA Passive 65C02 Bus-Trace Capture/Replay — Architecture & Fabric Budget

Status: **v0.1 design + host-testable core + `a2trace` CLI, 65C02 bridge
and strict integrity gate** (A2-1559 and A2-1588, GitHub #18, WPU FPGA P0).
Evidence class: **HOST** (this document, the C core and CLI in
`firmware/wpu-fpga/`, and the vendored cycle-stepped vrEmu6502 fixture used
by the bridge test). No RTL, no bitstream, and no physical-bench capture is
claimed here; the RTL and any bench run need separate owner-authorized
assignments.

## 1. Purpose and placement

The A2FPGA Multicard already sits in **slot 7** of the bench Enhanced //e and
provides HD Video plus a *virtual* Mockingboard answered from connector 7 at
slot-4 addresses (`$C4xx`; slot 4 itself stays empty — see
`docs/hardware/maux-deployment.md`, tests V4/V6). This tap adds passive bus
observation to that same card: it records what the 65C02 actually drove on the
motherboard bus so host-side replay can reconstruct opcode fetches, `$C0xx`
softswitch/slot I/O, and IRQ→RTI windows without a MAME boot.

Because the card lives in slot 7, the tap senses the full motherboard bus
across the slot connector; it does not need (and must not require) a physical
card in slot 4. The assignment phrase "Mockingboard cores on Slot 4" is read
here, per the deployment doc, as the virtual slot-4 Mockingboard function.

## 2. Passive-only safety invariant (non-negotiable)

> **The tap never drives any bus line.** Address, data, and control outputs
> of the FPGA pins connected to the bus-tap signals are configured as
> high-impedance inputs for the entire life of the design.

Concretely:

- FPGA I/O buffers for every sensed signal are input-only (no output
  enable, ever, in any state — including reset, configuration, and error
  states). A configuration fault must degrade to "no capture", never to
  bus contention.
- The tap asserts no `DEVSEL`/`IOSEL` itself. Those motherboard decode
  signals are *replica-decoded* inside the FPGA from the sensed address
  (e.g. IOSEL when `$C000-$CFFF` is addressed) purely to tag records
  (`A2F_FLAG_IOSEL`, `A2F_FLAG_DEVSEL`); nothing is driven back.
- The tap asserts no IRQ, no DMA, and no reset. `IRQ` and `RES` are sensed
  levels only.
- Bring-up order on the bench (future assignment): confirm input-only pin
  constraints in the pin report *before* powering the card in a populated
  machine; verify with a scope/logic check that no tap pin ever leaves
  high-Z during configuration.

Any RTL change that adds an output path to a tap pin fails review against
this section, regardless of test results.

## 3. Sensed signal set

| Signal | Width | Role in the tap |
|---|---|---|
| `A0..A15` | 16 | Recorded per captured cycle; address-range filter/trigger input |
| `D0..D7` | 8 | Recorded per captured cycle; opcode byte on inferred fetch cycles |
| `R/W` (raw) | 1 | Raw electrical level: **HIGH = READ**, **LOW = WRITE** (Apple IIe Reference Manual, table 7-19a). Normalized to `A2F_FLAG_WRITE` (1 = WRITE) at the edge with `a2f_rw_pin_to_flags()`; `a2f_flags_to_rw_pin()` restores the pin level |
| `IOSEL` | 1 | Motherboard select for `$C000-$CFFF` (sensed pin or in-FPGA replica decode) → `A2F_FLAG_IOSEL` |
| `DEVSEL` | 1 | Motherboard select for this slot's `$C100-$C7FF` (sensed pin or in-FPGA replica decode) → `A2F_FLAG_DEVSEL` |
| `IRQ` | 1 | Level sensed per cycle (`A2F_FLAG_IRQ` while asserted) |
| `RES` | 1 | Level sensed per cycle (`A2F_FLAG_RESET` while asserted) |
| slot clocks | — | Source/timing reference; the capture strobe and the 6502-equivalent cycle phase are derived from them (see the matrix below) |

Two signals the design does **not** have, and must not pretend to have:

- **CPU `SYNC` (opcode fetch).** The 65C02 SYNC pin is not routed to the
  expansion slots. Slot **pin 19** is **video composite SYNC** — the TV
  timing reference the A2FPGA video core needs — not a CPU opcode-fetch
  signal. `A2F_FLAG_SYNC` therefore has no physical pin: on silicon it
  can only be *inferred* from the sampled address/control stream, and in
  the HOST model it is produced by the emulator oracle (see §3.1 and
  §11).
- **PHI2.** The 6502 phase is likewise reconstructed from the slot
  timing rather than read from a pin; the host core models one
  already-sampled event per `a2f_capture_push()` and does not model edge
  selection.

### 3.1 Visibility matrix (GitHub #18)

What a slot-7 FPGA can actually know, by class:

| Signal / event | Class | Notes |
|---|---|---|
| `A0..A15`, `D0..D7` | **physical** | Driven by the 65C02/motherboard on the slot connector; sampled input-only |
| raw `R/W` (high = read, low = write) | **physical** | Sampled pin; normalized to `A2F_FLAG_WRITE` (1 = write) before it enters a record |
| `IOSEL`, `DEVSEL` | **physical** | Motherboard decode lines on the connector; the replica decode (when used) is inferred from the address, never driven |
| `IRQ`, `RES` | **physical** | Sensed levels only; the tap never asserts them |
| slot pin 19 `SYNC` | **physical, but video only** | Composite video sync for the display core; **never** treated as a CPU opcode fetch |
| slot clocks / `PHI0` | **physical** | Timing reference; phase is derived in-FPGA |
| 6502 cycle phase (`PHI2`-equivalent) | **inferred** | Reconstructed from the slot clocks; unproven until the RTL + a scope/analyzer run |
| opcode-fetch event (`A2F_FLAG_SYNC`) | **inferred** on silicon, **emu-oracle-only** in HOST | Never a sensed pin; silicon needs an unproven inference rule, the HOST bridge fills it from `vrEmu6502GetOpcodeCycle() == 0` |
| PC / opcode-boundary truth | **emu-oracle-only** | Available only from the cycle-stepped vrEmu6502 fixture used by the bridge test; not observable from a slot |
| `A2F_FLAG_MARKER` records | host-synthesized | In-band overflow/trigger markers; not sampled bus cycles |

Classes: `physical` = directly observable on the slot connector;
`inferred` = derived in-FPGA from physical signals, not itself a pin;
`emu-oracle-only` = exists only in the HOST test model, with no silicon
path. The mapping is machine-checked: `a2f_flag_visibility()` in
`a2fpga_trace.h`/`src/a2fpga_capture.c` returns the class of every record
flag and `test/test_a2fpga_gh18.c` asserts the table above.

### 3.2 Engine decoupling (passive tap vs A2-1652 active DMA, GitHub #19)

The passive tap and the streaming reducer are independent of the
**A2-1652 bulkio/DMA engine** in build, header and runtime terms:

- `a2fpga_trace.h`, `a2fpga_capture.h` and `a2fpga_replay.h` include no
  active engine header and the trace test/CLI binaries link no bulkio
  object; `firmware/wpu-fpga/Makefile` builds them from
  `src/a2fpga_capture.c`/`a2fpga_replay.c`/`a2fpga_synth.c` only.
- The reducer now speaks to the card through the engine-free vocabulary
  in `a2fpga_card.h` (bus-cycle typedef, softswitch addresses, RAM
  window, budget-plan arithmetic) and its unit test links without
  `src/a2fpga_bulkio.c`.
- Sharing the `$C0C0-$C0CF` window layout and the softswitch names is a
  register-map decision, not an engine dependency: a card carrying only
  the tap (or only the tap + reducer) is a valid build.

`test/check_gh18.sh` re-checks the header includes and the symbol tables
of the built test binaries, so the decoupling cannot silently regress.

## 4. Trigger, filter, and ring buffer

Host model: `a2fpga_capture_push()` in `firmware/wpu-fpga/src/`.

- **Filter** (all must pass): optional inclusive address range; `$C0xx`
  mode (any / only `$C000-$C0FF` / exclude `$C0xx`); required flag
  mask/value (e.g. SYNC-only opcode tracing, IOSEL-only I/O tracing).
- **Trigger**: mask/value on the flag byte, in one of three modes —
  off (filter decides), only (capture only trigger matches), or window
  (a match opens a window capturing the next N filter-passing events,
  trigger included).
- **Ring buffer**: fixed-depth record ring in caller/FPGA BRAM. When full,
  the oldest record is overwritten and the **drop counter** increments by
  one per overwrite; the counter is carried in the file header so a
  replay consumer always knows the trace is lossy at the head. The
  surviving head record keeps its original delta, so reconstructed
  absolute cycles of survivors stay exact (proven by HOST test).
- **Cycle counter**: 32-bit wrapping cycle stamp; wire delta is the
  wrapping difference from the previous *captured* record, so filtered
  events accumulate into the next captured delta.

## 5. Wire/file format: `a2trace_v1` (version 0.1)

Little-endian, packed, no host-struct dumps. Defined by
`firmware/wpu-fpga/include/a2fpga_trace.h`; encoded by
`a2f_capture_serialize()`, decoded/validated by `a2f_replay_decode()`.

Header (48 bytes):

| Offset | Field | Notes |
|---|---|---|
| 0 | `magic` u32 | `A2TR` (`0x32525441`) |
| 4 | `version` u16 | `(major<<8)\|minor` = `0x0001` for v0.1 |
| 6 | `header_len` u16 | 48 |
| 8 | `record_size` u16 | 8 |
| 10 | `reserved` u16 | 0 in v0.1 |
| 12 | `capacity_records` u32 | Ring depth the capture ran with |
| 16 | `total_cycles` u64 | Sum of all record deltas (validated on decode) |
| 24 | `recorded` u64 | Records in this file (validated against payload length) |
| 32 | `dropped` u64 | Ring-overwrite drop counter |
| 40 | `trigger_hits` u64 | Trigger matches during capture |

Record (8 bytes): `delta_cycles` u32, `address` u16, `data` u8, `flags` u8
(`A2F_FLAG_*` bitmask: WRITE, SYNC, IRQ, RESET, IOSEL, DEVSEL, MARKER).
`WRITE` is the normalized semantic bit (1 = write; the raw slot pin is
high for read — §3), not a pin level. `SYNC` is an inferred/emu-oracle
event, never a sensed pin — slot pin 19 is video composite sync (§3.1).
Marker records (`FLAG_MARKER`, data = `A2F_MARKER_OVERFLOW`/`_TRIGGER`)
reserve in-band signaling for the RTL; the v0.1 host capturer does not
synthesize them (overflows travel in the header drop counter).

Decode rejects: bad magic, unsupported version, `header_len != 48`,
`record_size != 8`, truncated header/record, header-vs-payload record
count mismatch, and total-cycles mismatch. All rejections are covered by
HOST tests.

## 6. Replay oracle

`a2f_replay_decode()` + `a2f_replay_accumulate()` produce a deterministic
summary: record count, total cycles, opcode fetches (SYNC), read/write
split, `$C0xx` total with softswitch (`$C000-$C07F`) vs slot-I/O
(`$C080-$C0FF`) split and a 16-bucket `$C0xx` histogram (`(addr>>4)&0xF`),
drop/trigger counters from the header, IRQ event count, widest
IRQ-to-IRQ gap, RTI fetches (SYNC cycle whose data byte is `0x40`), and
first-IRQ→first-RTI latency in reconstructed cycles. Absolute cycles are
the running sum of deltas, so IRQ-window latency is exact even across
filtered gaps and 32-bit counter wrap.

## 7. Fabric budget (v0.1 engineering budget — UNVERIFIED ESTIMATES)

> **These numbers are guesses, not synthesis evidence (GitHub #18).** No
> RTL for the tap has been synthesized and no part has been fitted. The
> 10,000-LUT device class, the video/Mockingboard/tap LUT estimates, the
> 1,200 flip-flops and the 64 KiB BRAM ring are engineering placeholders.
> `A2F_BUDGET_VERIFIED` is 0 in `a2fpga_trace.h`; replace the table with a
> real synthesis report (and per-resource utilization) before claiming a
> fit.

Assumed device class: small FPGA of the size already carrying A2FPGA video
+ Mockingboard. Constants live in `a2fpga_trace.h` and are checked by
`a2f_budget_check()` — an arithmetic-consistency check only:

| Consumer | LUT budget | Notes |
|---|---|---|
| Assumed fabric total | 10,000 | Budget ceiling, not a specific part |
| Existing HD Video core | 3,500 | Estimate; replace with synthesis report when RTL lands |
| Existing virtual Mockingboard | 1,500 | Estimate; same |
| **This bus tap** | **2,500** | Address/data capture, decode, filter, trigger, ring control |
| Sum | 7,500 | 2,500 LUT margin under the assumed ceiling |

| Resource | Budget |
|---|---|
| Tap flip-flops | 1,200 |
| Ring depth | 8,192 records |
| Ring storage | 8,192 × 8 B = **64 KiB BRAM** (unverified estimate) |

The tap's LUT estimate covers: input registers for 16+8+control lines,
IOSEL/DEVSEL replica decode, range/$C0xx/flag filter comparators, trigger
window counter, 32-bit cycle counter + delta, and ring write/read pointer
logic. It excludes any host-transfer engine (USB/Ethernet offload is a
later assignment and must re-budget). If synthesis exceeds 2,500 LUT, the
first cuts are trigger-window generality and the DEVSEL replica decode —
never the passive-only input buffers or the drop counter.

**A2-1862 correction — the real part (see
`a2fpga-hardware-toolchain-audit.md`).** The production A2N20v2 carries a
Gowin **GW2AR-18** (`GW2AR-LV18QN88C8/I7`), not a generic 10k-LUT part:
20,736 LUT4, 15,750 registers, 46 BSRAM blocks (103.5 KiB), 24 DSP. The
committed classic-build PnR report (Gowin V1.9.12.01, 2026-08-08) shows
Logic 8,560 (42%), Register 4,227 (27%), **BSRAM 40/46 (87%)**, DSP 14/24;
the Enhanced build of the same FPGA uses **BSRAM 46/46**. So the tap's
2,500 LUT / 1,200 FF fits the free logic/registers, but the **64 KiB /
8,192-record ring is infeasible**: only 6 BSRAM blocks (13.5 KiB) are
free, capping the ring at **1,728 records** (`A2F_TAP_RING_RECORDS_MAX`).
Both PLLs and all long-wire clocks are already consumed; the tap must
stay in the existing 54 MHz `clk_logic` domain. `A2F_BUDGET_VERIFIED`
remains 0 until the tap itself is synthesized.

## 8. Host core status and next steps

Done (HOST, A2-1559): format constants, filter/trigger/ring capturer with
no dynamic allocation, deterministic serializer, validating replay decoder
with summary oracle, and deterministic unit/roundtrip tests.

Done (HOST, A2-1588): the zero-allocation `a2trace` CLI (generate/inspect/
verify/export/import, deterministic synthetic scenes), the strict
integrity checker with stable verdict names, the differential replay
oracle against a cycle-accurate 65C02 fixture (the repo's vendored
vrEmu6502, the core `tools/a2emu65` is built on), and bounded
mutation/truncation fuzzing — all wired into `make -C firmware/wpu-fpga
test` and `test-asan`.

Done (HOST, A2-1827, GitHub #18): raw R/W polarity corrected
(`HIGH = READ`/`LOW = WRITE`, normalized `A2F_FLAG_WRITE` separated from
the pin with bidirectional convert/test), the false slot pin-19 CPU
`SYNC` assumption removed and replaced by the §3.1 visibility matrix,
the passive tap/reducer decoupled from the A2-1652 bulkio engine
(`a2fpga_card.h`, engine-free links), and the fabric/BRAM numbers marked
unverified pending a synthesis baseline.

Done (HOST/RTL-sim, A2-1862, GitHub #18): the passive cycle-timestamped
bus tap + configurable filter model and RTL reference
(`rtl/a2fpga_passive_tap.v`), the device headroom baseline from the real
PnR report, the `--emit-vectors`/`--check-vectors` golden-vector gate,
and a cross-validation harness (`test/test_a2fpga_passive_tap.c` +
`test/run_passive_tap.sh`) fed by real vrEmu6502 65C02 bus cycles and
retained `a2trace_v1` corpora (§15).

Not done (separate assignments, owner authorization required where noted):
bitstream synthesis/P&R of the tap itself and pin constraints (so every
LUT/BRAM number for the tap stays unverified and `A2F_BUDGET_VERIFIED`
stays 0); PHI2 sampling-point selection and the inferred-opcode-fetch
rule; host transfer path; physical-bench capture on the Enhanced //e
(bench lease + serial rules apply; `/dev/ttyUSB0` was not touched by
this task); correlation of a bench trace against `a2emu65`/MAME oracles
(the HOST bridge models the bus, it does not run the full //e machine
model).

## 9. `a2trace` host CLI (A2-1588)

`firmware/wpu-fpga/src/a2trace_main.c` builds the `a2trace` binary. It
performs **no dynamic allocation** of its own: all buffers are static and
sized to the fabric budget (8192 records × 8 B + 48-byte header = 65,584
bytes), so a file larger than the budget is rejected as too large rather
than silently truncated. I/O is POSIX `open`/`read`/`write`; output
formatting uses a fixed 512-byte line buffer.

| Command | Purpose |
|---|---|
| `gen <out.a2tr> [--scene NAME] [--capacity N] [--records N] [--seed N]` | deterministic synthetic capture; scenes `all` (default), `slot-io`, `lc-bank`, `irq-rti`, `dma-wrap`, `overrun` |
| `info <file.a2tr>` | header preview, CRC-32 digests, strict verdict, full replay summary (`verdict`, `records`, `total_cycles`, read/write/SYNC/IRQ counts, `$C0xx` histogram, softswitch/slot split and transitions, IRQ→RTI latency, drop/trigger counters) |
| `verify <file.a2tr>` | strict verdict only: `verdict=ok` or `verdict=fail:<name>` plus a reason and, for record-level failures, the offending index/address/data/flags |
| `export <file.a2tr> [--out <file.txt>]` | one text line per decoded record (`abs`, `delta`, `addr`, `data`, `flags`, tag names) plus a summary trailer |
| `import <file.a2tr> --out <file.a2tr>` | strict-verify, decode, canonical re-encode; prints `byte-identical=1` or fails integrity when the re-encode differs |
| `stats <file.a2tr> [--json] [--top N]` | deterministic summary: opcode fetches, `$C0xx` read/write totals with per-slot `$C080-$C0FF` breakdown, IRQ count, IRQ->RTI min/max/mean, top-N hot PCs (ties broken by ascending PC) |
| `diff <a.a2tr> <b.a2tr>` | header metadata + record-by-record compare; exit 0 identical, 1 divergent (first index/abs cycle/fields printed), 2 invalid args or corrupt input |

Exit codes: 0 success, 2 usage, 3 I/O or file too large, 4 integrity
failure. `-h`/`--help` prints usage on stdout and exits 0; an unknown
command prints usage on stderr and exits 2.

`stats` folds a decoded capture into deterministic metrics: SYNC-fetch
counts per 16-bit PC (the top-N selection scans counts with a strict `>`
so ties keep the lowest PC), `$C000-$C0FF` read/write totals plus the
eight 16-byte slot buckets of `$C080-$C0FF`, and the IRQ->RTI aggregate
over every completed pair (count/min/max/mean; the mean is integer
`sum/count`). `--json` emits the same numbers as one machine-readable
object; `stats -h/--help` exits 0. `diff` compares the header metadata
(capacity/recorded/dropped/trigger_hits/total_cycles/version) first and
then each record in order, printing the first divergent index, its
reconstructed absolute cycle and both sides' delta/address/data/flags;
malformed inputs print `diff=invalid reason=<strict-verdict>`. An empty
capture (`gen --scene empty`) is valid and reports zeroed metrics.

The `gen` scenes are pure functions of `(scene, seed, records)`, so two
runs are byte-identical and the CLI e2e gate asserts it with `cmp`:

- `slot-io` — opcode fetches with `$C080-$C0FF` slot-I/O bursts,
  keyboard/video softswitch reads, speaker writes.
- `lc-bank` — Language Card bank switches `$C080-$C08B` with
  `$D000-$D7FF` accesses between them, plus `$C050-$C057` and
  `$C00C/$C00D/$C010`.
- `irq-rti` — opcode fetches, an IRQ level window, the `$FFFE/$FFFF`
  vector fetch, handler entry, device ack at `$C400` (the virtual
  Mockingboard window) and an RTI fetch.
- `dma-wrap` — a back-to-back fill burst sized (`--records`) to wrap a
  small ring (`--capacity`) and drive the drop counter.
- `overrun` — sampled cycles plus in-band `A2F_MARKER_OVERFLOW` /
  `A2F_MARKER_TRIGGER` marker records.

## 10. Strict integrity verdicts and fuzzing (A2-1588)

`a2f_trace_check()` scans in a fixed order and returns the first verdict
with the first offending record fields where applicable:

| Verdict | Meaning |
|---|---|
| `trunc-header` | `buf == NULL` or `len < 48` |
| `bad-magic` / `bad-version` | magic ≠ `A2TR` / version ≠ `0x0001` |
| `bad-header-len` / `bad-record-size` | `header_len != 48` / `record_size != 8` |
| `bad-reserved` | reserved word at offset 10 is not 0 |
| `trunc-record` | payload length is not a multiple of 8 |
| `count-mismatch` | `header.recorded` disagrees with the payload |
| `bad-capacity` | `capacity_records == 0` or `recorded > capacity` |
| `bad-flags` | `IOSEL` on an address outside `$C000-$CFFF`, or `DEVSEL` without `IOSEL` |
| `bad-marker` | marker data is not `A2F_MARKER_OVERFLOW`/`_TRIGGER`, or a marker carries `SYNC` |
| `total-mismatch` | `header.total_cycles` is not the sum of record deltas |

`a2f_replay_decode()` remains the permissive structural decoder (and now
validates the total unconditionally); anything it rejects is also
rejected by the strict checker, but not vice versa. `test_a2fpga_fuzz.c`
is bounded and deterministic: 17 targeted malformations each assert the
exact verdict, three accepted marker/flag combinations stay accepted,
2,048 pseudorandom single-bit mutations assert no crash and
verdict-range consistency (a mutation accepted by the checker must also
decode), and the CLI e2e gate re-checks three malformations through the
binary's exit code and `verdict=` line.

## 11. Differential replay oracle & 65C02 bridge (A2-1588)

`test/test_a2fpga_bridge.c` runs a real hand-assembled 65C02 program on
the repo's vendored, cycle-stepped **vrEmu6502** core (`CPU_W65C02`,
`tools/vendor/vrEmu6502/` — the same core `tools/a2emu65` uses, so the
test stays hermetic). A tap records every bus access into the capture
ring and into an independent reference array in parallel; `A2F_FLAG_SYNC`
is filled from the **emulator oracle** (`vrEmu6502GetOpcodeCycle() == 0`
with the current opcode address) — the HOST-only stand-in for the
inferred on-silicon event, because the CPU SYNC pin is not on the slot
connector (§3.1) — and the first 12 fetched opcodes are asserted against
the hand listing so the classification cannot silently drift.

The fixture program exercises all the shapes the format exists for:
`SEI`/`LDA`/`STA`/`LDX`/`LDA abs,X`/`STA abs,X`/`DEX`/`BNE`/`CLI`/`JMP`
in a 5-iteration loop with `$C030` and `$C000,X` accesses, an injected
IRQ level after `CLI`, the `$FFFE/$FFFF` vector fetch, a handler that
acks the device at `$C400` and an `RTI`. The bridge test then proves:

- **capture = reference**: record identity, and seen/filtered/dropped/
  captured/trigger counters equal an independent reference capture model;
- **oracle = reference**: every `a2f_replay_stats_t` field equals a
  reference accumulator over the raw bus stream, including cycle totals,
  `$C0xx` buckets, IRQ gap and IRQ→RTI latency, and softswitch
  transitions;
- **filter/trigger invariants**: an 8-case matrix (none, SYNC-only,
  `$C000-$C0FF` + IOSEL, `$C0xx`-exclude, trigger-only IRQ,
  IRQ-window-4, plus 32/16-record wrap runs) matches the reference model;
- **byte-identical replay**: `decode → a2f_trace_encode` reproduces the
  file, and replaying absolute cycles through a fresh capture ring
  reproduces it byte-for-byte (the CLI `import` contract, exercised end
  to end by `test/run_cli_e2e.sh`).

## 12. WSP trace service (`WSP_SVC_TRACE`, A2-1589)

`firmware/wpu-rp2350/include/wpu_trace_svc.h` +
`src/wpu_trace_svc.c` relay the passive capture over the WPU wire
protocol (CRC-16/CCITT-FALSE frames on bounded SPSC rings). The service
attaches to a `wpu_proto_t` through the command hook, so legacy
PING/CAPS/ECHO/RESET frames keep working on the same rings, and boards
advertise `WPU_CAP_TRACE` in their CAPS record. Zero dynamic allocation:
the capture ring storage is caller-owned (`a2f_event_t *storage`), and
each response is built in a bounded stack payload.

| request | response | payload |
|---|---|---|
| `TRACE_ARM` `0x30` | `0xB0` | request: 15-byte filter descriptor (below); response: empty |
| `TRACE_STATUS` `0x31` | `0xB1` | request: empty; response: fixed 56-byte status (below) |
| `TRACE_DRAIN_CHUNK` `0x32` | `0xB2` | request: `u32 start_record`, `u8 want_records`; response: `u32 start`, `u16 count`, `u8 last`, `u8 reserved`, then `count` record bytes |
| `TRACE_RESET` `0x33` | `0xB3` | empty; clears the ring/counters and disarms |

Service statuses are an append-only block: `0x00 OK`, `0x40 BAD_PAYLOAD`
(wrong length / inverted address range / trailing bytes on an empty
command), `0x41 BAD_FILTER` (detail byte = field id `1` addr range,
`2` io_mode, `3` trigger_mode), `0x42 BAD_INDEX` (detail u32 = offending
start record), `0x43 BAD_CHUNK` (detail byte = offending want count).
Malformed *frames* still produce `WPU_T_FAULT` from the protocol (bad
version/len/type/CRC; bad magic is silently rescanned), and a well-formed
frame after any fault is served normally.

`TRACE_ARM` resets the ring, applies the descriptor and starts
capturing; re-arming restarts the capture. Pushes while disarmed are
dropped silently. The filter descriptor is the `a2f_filter_t` field set:
`u8 addr_filter_en`, `u16 addr_lo`, `u16 addr_hi`, `u8 io_mode`,
`u8 required_mask`, `u8 required_value`, `u8 trigger_mode`,
`u8 trigger_mask`, `u8 trigger_value`, `u32 window_events`. The
`TRACE_STATUS` record carries `armed`, `last_error`, `capacity_records`,
`ring_count` (= header `recorded`), `max_chunk_records` (31),
`total_cycles`, `dropped`, `trigger_hits`, `seen`, `filtered_out` and
`captured` as little-endian fields.

Drain contract: a chunk serves up to 31 records per frame
(`8 + 31x8 = 256` bytes exactly); the host walks `start_record` until
`last` and rebuilds the 48-byte header from the `TRACE_STATUS` fields,
then `a2f_trace_encode()` produces the exact file
`a2f_capture_serialize()` would have written. A drained stream is
consistent only while the sample source is quiescent — stop feeding
cycles, then STATUS + drain; the header `dropped` counter reports any
ring-overwrite loss if a drain raced the source.

`firmware/wpu-rp2350/tests/test_wpu_trace_wsp.c` proves the contract:
real vrEmu6502 65C02 bus cycles tapped into the service, ARM/STATUS/
DRAIN/RESET driven through the actual `wpu_proto` parser and CRC-16
framing, and the rebuilt file checked byte-for-byte against the direct
serializer and with `a2f_trace_check() == A2F_CHECK_OK`. It also covers
the legacy commands with the hook attached, filter-descriptor wire
roundtrips and per-filter record invariants, ring wraparound over the
wire (drop counter included), and exact malformed/bounds verdicts
(bad CRC/version/len/type, truncated-frame recovery, drain bounds, and
whole-frame TX-ring overflow drops). `make -C firmware test` runs it
inside the unified WPU suite.

## 13. Userland CLI: `wpuctl trace` (A2-1590)

`/bin/wpuctl` (`apps/maux/wpuctl.c`, A2-1567) speaks the same service
over the slot register window:

```
wpuctl trace arm [--addr LO:HI] [--io any|only|none] [--sync]
                 [--trig-irq] [--window N]
wpuctl trace status
wpuctl trace drain <out.a2tr>
wpuctl trace reset
```

- `arm` resets the ring and applies the filter descriptor. `--addr
  LO:HI` (hex, inclusive) sets the address range; `--io only` restricts
  to `$C000-$C0FF`, `--io none` excludes it; `--sync` requires the SYNC
  flag; `--trig-irq` selects trigger-only on the IRQ level; `--window N`
  selects the IRQ trigger with an N-event capture window (order
  independent).
- `status` prints `armed`, `rec<count>/<capacity>`, the low-32-bit
  `total` cycles and the last service error byte.
- `drain <out.a2tr>` walks `TRACE_DRAIN_CHUNK` (31 records per frame),
  writes the 48-byte header from the `TRACE_STATUS` fields (u64
  counters kept as lo/hi halves so the 16-bit guest never does 64-bit
  arithmetic) and streams the record bytes. The file is exactly what
  `a2f_capture_serialize()` would write; the host e2e compares the two
  byte-for-byte.
- `reset` clears the ring/counters and disarms. `wpuctl trace -h` exits 0.

Typical session:

```
wpuctl trace arm --io only --sync   # capture $C0xx opcode fetches
... let the machine run ...
wpuctl trace status
wpuctl trace drain capture.a2tr
wpuctl trace reset
a2trace verify capture.a2tr         # host: strict a2trace_v1 gate
a2trace info capture.a2tr           # histograms, IRQ->RTI, drops
```

`firmware/wpu-rp2350/tests/test_wpuctl_loopback.c` drives these core
commands against the real proto/service in process (filter, drain
rebuild, `BAD_FILTER`/`BAD_INDEX` error paths, re-arm/reset). The
device harness additionally runs a **combined `WSP_SVC_MOD` +
`WSP_SVC_TRACE`** session (A2-1593): a composite proto hook dispatches
trace types to `WSP_SVC_TRACE` and `0x20..0x26` to the `wpu_mod_v1`
bridge on the same rings, so the session arms the capture, loads and
execs the builtin `sum` module over `wpuctl` (`result 477`), captures
real 65C02 cycles while the module is resident, drains the `.a2tr`, and
repeats twice; `scripts/test-wpuctl-host.sh` requires both runs to be
byte-identical and passes one through `a2trace verify`, `stats`
(`--json` too) and `diff`. The full
e2e goes further: `tests/host_trace_device.c` fork/execs the **real
host-compiled `wpuctl` binary** (`-DWCTL_HOST_PIPE`: WSP bytes on fd
3/4, stdout human) against a device that serves the protocol over pipes
and captures real vrEmu6502 65C02 bus cycles between commands;
`scripts/test-wpuctl-host.sh` runs the workflow and then `a2trace
verify`/`info` on the guest-drained file. The 65C02 build links `-Oz`
(A2-1590) so the trace commands fit the `$BE00` userland budget with
soft-stack headroom (`check-tool-stack.py` PASS; frame 169 in 564 bytes
of room, 8.2 KiB `$BE00` margin at 38,329 bytes).

## 14. Non-goals for v0.1

No bus driving of any kind (§2); no modification of kernel, OS, or apps
guest bytes (this task touches 0 files under `os/` or `apps/`); no
cycle-exact PHI2 modeling in the host core; no claimed relationship
between replay statistics and wall-clock time beyond reconstructed cycles.

## 15. Passive tap RTL + cross-validation (A2-1862)

`include/a2fpga_passive_tap.h` + `src/a2fpga_passive_tap.c` are the
executable hardware reference; `rtl/a2fpga_passive_tap.v` +
`rtl/tb_a2fpga_passive_tap.v` are the synthesis-oriented Verilog-2001
form, run by `make rtl-check` when iverilog/verilator is present. The tap
is shaped like hardware rather than like the software capturer:

- `a2f_tap_sample()` takes **raw sensed pin levels only**
  (`a2f_tap_pins_t`: addr, data, raw R/W pin, IOSEL/DEVSEL, IRQ, RES).
  There is no PC, no CPU-internal state, and no SYNC input: the RTL port
  list exposes every bus signal as `input wire` and has no bus output at
  all. `A2F_FLAG_SYNC` enters a record only through the explicitly
  gated HOST oracle path (`a2f_tap_set_oracle_sync`, default off) that
  models the A2-1588 bridge; `A2F_FLAG_MARKER` is never sampled.
- The ring stores **8-byte absolute-timestamp records**
  (`{cycle[31:0], addr[15:0], data[7:0], flags[7:0]}`); one 32-bit
  `evicted_cycle` shadow register preserves the oldest survivor's delta
  across overwrites, so `a2f_tap_drain()`/`a2f_tap_serialize()` are
  byte-identical to `a2f_capture_t` for the same accepted stream.
- The filter adds **normalized R/W polarity** (any / read-only /
  write-only) and **slot `$C080+` / `$C100+` decode** (slot 0-7 or any;
  slot 0 has no ROM window) to the address range, flag mask and
  off/only/window trigger. Slot windows: I/O `$C080+16*slot..+15`, ROM
  `$C100+256*(slot-1)..+255`.
- Overflow is hardware status: `overflow_count` + sticky bit, never an
  in-band record; the v0.1 ring cap is corrected to
  `A2F_TAP_RING_RECORDS_MAX` = 1,728 by `a2f_device_headroom_check()`.

`test/test_a2fpga_passive_tap.c` cross-validates, on real traces:

| Section | What it proves |
|---|---|
| A | 100% observable-event parity on a vrEmu6502 65C02 trace; no SYNC/MARKER without the oracle path; oracle SYNC count == opcode fetch count; IOSEL/DEVSEL classes; raw-pin round trips |
| B | 14-config filter matrix (range, R/W polarity, slot 4 I/O + ROM, any-slot I/O, flag masks, trigger only/window) with 100% selection parity against an independent predicate; slot-map edge cases |
| C | overflow counter/sticky/survivor order and exact surviving deltas; filtered gaps accumulate into the next captured delta |
| D | ring integrity across capacities {1,2,7,64,1728} and 32-bit cycle wrap, with **byte-identical serialization** against `a2f_capture_t` |
| E | retained `a2trace_v1` corpus replay -> byte-identical re-encode (`--corpus FILE...`) |
| F | deterministic golden vectors (`--emit-vectors`/`--check-vectors`) for the RTL testbench |

`test/run_passive_tap.sh` adds reproducibility x2 (plain + ASan/UBSan),
vector determinism, corpus re-encode and the optional `a2emu65` fetch
cross-check (`--dump-program2`/`--emit-fetches` vs `a2emu65 --trace`).
All of it is HOST/RTL-sim evidence: no synthesis, no bitstream, no card.

**Phase 2 (A2-1871):** `rtl/a2fpga_tap_mmio.v` wraps the tap in a
16-byte slot-register window at `$C080 + (slot << 4)` (default
`RING_AW=10` = 1,024 records = 4 BSRAM blocks, leaving 2 of the 6 free
blocks). Registers: CTRL (ARM / sticky-clear / ring-reset), STATUS, ID
(`0x54`), CAPS, address range, FILT (normalized R/W + slot mode + any +
trigger mode), SLOT, required/trigger masks and values, window, and an
IDX/DATA pair for the virtual counters (`count`, `overflow`, `cycle`,
`captured`, `filtered`, `triggers`) plus a byte-wise ring drain
(`IDX >= 0x80` starts the drain; DATA auto-advances through the 8-byte
records with a BRAM-latency pipeline). The tap gained `cycle_en` (one
timestamp per sensed bus cycle) and low-16-bit counter outputs so the
wrapper can mirror the C model exactly. `include/a2fpga_tap_mmio.h` +
`src/a2fpga_tap_mmio.c` are the C twin; `include/a2fpga_tap_guest.h` +
`src/a2fpga_tap_guest.c` are the fail-closed 65C02 control/drain helper
(slot 0-7 binding, card-ID check, reserved-encoding rejection,
bounds-checked drain). `test/test_a2fpga_tap_guest.c` runs the guest
against the C register model (plain + ASan/UBSan), emits decimal golden
vectors replayed by `rtl/tb_a2fpga_tap_mmio.v` for bit-for-bit
C-vs-RTL parity, and produces the BSRAM packing/capture-window study
(`docs/hardware/wpu/a2fpga-passive-tap-packing.md`).

**Phase 3 (A2-1872):** `guest/a2tapctl.c` is a fail-closed 65C02
diagnostic CLI (`status`, `arm [all|io|slot]`, `reset`, `clear-ovf`,
`drain [max]`, `-s 0..7`, `-h`) built on the guest helper; it links at
10,308 bytes ($0800-$3044) and is host-tested against the C register
model (64 checks). `test/test_a2tapctl_e2e.c` runs a hand-assembled
65C02 routine on vrEmu6502 whose bus routes `$C0C0-$C0CF` to the C MMIO
device while every cycle is sensed by the tap; the routine programs the
I/O-only and slot-only filters, arms, runs a workload, drains 16
records through `$C0CE`/`$C0CF`, and the guest-drained bytes are
byte-identical to the host model's `.a2tr`. The same run emits decimal
golden vectors that `rtl/tb_a2fpga_tap_mmio.v` (compiled with
`-DE2E_RING_AW6`) replays for end-to-end C-vs-RTL parity. The strict
Verilator lint caught a missing `CTRL.STICKY_CLR` path in the RTL (now
fixed), and the Yosys `synth_gowin -family gw2a` probe
(`docs/hardware/wpu/a2fpga-passive-tap-synth.md`) shows the default
1,024-record tap synthesizes to **4 BSRAM blocks / 446 DFF / 837 LUT**
(1,396 LUT without ALU) against 6 free blocks and 12,176 free LUTs —
while a single 64-bit-wide ring memory would have mapped to 62k FFs,
which drove the two-32-bit-memory split.

**Phase 4 (A2-1886):** the open-source flow was completed end to end:
`nextpnr-himbaechel-gowin` 0.9-3 (+ the GW2A-18C chipdb) places and
routes `rtl/tap_pnr_top.v` for `GW2A-LV18QN88C8/I7` at **156.18 MHz**
against the 54 MHz `clk_logic` constraint (BSRAM 4/46, DFF 404, LUT4
874), and `gowin_pack` emits a 6.9 MB `.fs` (never flashed). The
synthesis is guarded by `make synth-gate` (BSRAM ≤ 4, LUT ≤ 2000, DFF ≤
1200, BSRAM inferred) with a parser selftest in `make test`, and
`make par-gate` re-runs the P&R probe. `a2tapctl` was packaged and
smoke-booted once under MAME on a stock slot 4: it fails closed with
`no A2FPGA tap card (id != 0x54)` and `rc=4` (0 leftover containers).

**Phase 5 (A2-1891):** the positive path is now parity-checked three
ways on a held-out `a2trace_v1` trace (`a2trace gen --scene irq-rti
--capacity 64 --records 24 --seed 7`, 22 records): the committed
`a2tapctl` CLI runs against the MMIO model on the **host**, on **65C02
under a2emu65** (`test/a21891_guest_parity.c`, output dumped from
`$4000`), and through the **RTL testbench** (`test/a21891_vectors.txt`
replayed by `tb_a2fpga_tap_mmio`); all three drained outputs are
byte-identical (978 bytes, sha256 `8e86600c…`). The MMIO model is
silicon-shaped, so the trace's emu-oracle `SYNC` bits are stripped in
the expected records and vectors. `make parity-gate` runs the gate;
`par-gate` is an 8-seed sweep that fails below 108 MHz (min 143.47 /
median 155.30 / max 162.15 MHz, identical across repeated runs).

**Phase 6 (A2-1896):** `make rtl-check` is now honest. The regression
gate captures every testbench log and rejects any line carrying a FAIL
token (`test/run_rtl_tb.sh` + `test/check_rtl_log.py`, with a
`--selftest` that injects a FAIL and asserts rejection); the
testbenches also `$fatal` on their FAIL paths, so `vvp`'s post-`$stop`
exit 0 can no longer hide a failure. Two real defects were fixed:
`tb_a2fpga_regs` wrote `LANE1_SEED` without the `0x80` AUTO bit (so the
seed never latched), and `tb_a2fpga_tap_mmio` had never tested anything
— `$fgets` right-justifies its register, so the fixed-MSB command
decode missed every line and the replay silently passed. Making that
replay real exposed and fixed four C-vs-RTL divergences: the drain byte
order was reversed (flags first instead of cycle first), virtual DATA
reads did not auto-increment the index, the drain did not deactivate
after the ring was consumed, and the drain did not offset by the ring
head (wrong records after wrap). The parity generator also emitted the
WRITE flag instead of the raw active-low R/W pin on `S` vectors. The
negative path (capacity-8 overflow: 14 evictions, `clear-ovf`, sticky
bit, bad commands) is now a second three-way parity scenario, and the
P&R sweep covers 8 seeds.

Canonical defect count (A2-1915): **8 testbench/RTL defects** = 7
hidden `tb_a2fpga_tap_mmio`/RTL defects (vacuous command decode,
`rdata` sampled after the strobe edge, `-DE2E_RING_AW3` ignored, and
the four drain divergences above) + 1 `tb_a2fpga_regs` LANE1_SEED bug.
The parity-generator `S`-vector R/W fix is a fixture-generator bug,
counted separately.

**Closeout (A2-1903):** `make -C firmware/wpu-fpga gh18-closeout` runs
the whole #18 gate set twice (`test`, `test-asan`, `rtl-check` incl. the
injected-FAIL selftest, `parity-gate`, `synth-gate`, `par-gate` 8 seeds)
and asserts the normalized outputs are byte-identical, then prints the
canonical digest (`test/run_gh18_closeout.sh`). Two runs: gates PASS,
parity A `8e86600c…` / B `b8ebe980…`, 5 mmio TB passes / 0 FAILs, seeds
min 143.47 / median 155.30 / max 162.15 MHz, digest
`3c92a0935d0b29659c548a4a7bbbe7e0d4471aca500fea91377ee6e7a42c67ba`.
A fresh checkout needs no other step: the target builds the maux SDK
runtime (`make maux-sdk`, for the 65C02 parity harness) and the held-out
trace once before the two-run assertion, and each gate's `make` rc must
be 0 in both runs in addition to its PASS marker (A2-1915).

**GitHub #51 / A2-3799 flight recorder:** the passive tap is extended by
`A2F_TRIG_PRE` bounded pre-event crash ring semantics (mode 3, MMIO STATUS
bits `0x10` TRIGGERED / `0x20` FROZEN) and the
`a2fpga_flight_recorder` profile-counter wrapper plus `a2trace
hwprofile`/`hwcrash` CLI and MAME oracle; see
[`a2fpga-flight-recorder.md`](a2fpga-flight-recorder.md) for retention,
attribution, CLI contracts and resource/timing evidence.
