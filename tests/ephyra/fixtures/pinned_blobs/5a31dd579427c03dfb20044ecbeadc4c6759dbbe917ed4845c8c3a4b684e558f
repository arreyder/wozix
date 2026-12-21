# A2FPGA Passive 65C02 Bus-Trace Capture/Replay — Architecture & Fabric Budget

Status: **v0.1 design + host-testable core** (A2-1559, GitHub #18, WPU FPGA P0).
Evidence class: **HOST** (this document and the C core in `firmware/wpu-fpga/`).
No RTL, no bitstream, and no physical-bench capture is claimed here; the RTL
and any bench run need separate owner-authorized assignments.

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
| `D0..D7` | 8 | Recorded per captured cycle; opcode byte on SYNC cycles |
| `RW` | 1 | Read/write tag (`A2F_FLAG_WRITE` when high) |
| `PHI0` | 1 | Source/timing reference; capture strobe derived from the active edge the RTL samples (see timing note) |
| `PHI2` | 1 | 6502 cycle phase; one record per PHI2 cycle at most |
| `SYNC` | 1 | Opcode-fetch tag (`A2F_FLAG_SYNC`) |
| `IRQ` | 1 | Level sensed per cycle (`A2F_FLAG_IRQ` while asserted) |
| `RES` | 1 | Level sensed per cycle (`A2F_FLAG_RESET` while asserted) |
| `DEVSEL` (replica decode) | 1 | Derived in-FPGA address decode → `A2F_FLAG_DEVSEL` |
| `IOSEL` (replica decode) | 1 | Derived in-FPGA address decode (`$C000-$CFFF`) → `A2F_FLAG_IOSEL` |

Timing note (RTL, future assignment): sample address/data/RW/SYNC/IRQ on the
PHI2 edge at which the 65C02 guarantees them valid, and qualify with the
motherboard's own cycle timing rather than free-running the FPGA clock.
The host core (`firmware/wpu-fpga/`) models one already-sampled event per
push; it does not model PHI2 edge selection.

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

## 7. Fabric budget (v0.1 engineering budget)

Assumed device class: small FPGA of the size already carrying A2FPGA video
+ Mockingboard. Constants live in `a2fpga_trace.h` and are checked by
`a2f_budget_check()`:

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
| Ring storage | 8,192 × 8 B = **64 KiB BRAM** |

The tap's LUT estimate covers: input registers for 16+8+control lines,
IOSEL/DEVSEL replica decode, range/$C0xx/flag filter comparators, trigger
window counter, 32-bit cycle counter + delta, and ring write/read pointer
logic. It excludes any host-transfer engine (USB/Ethernet offload is a
later assignment and must re-budget). If synthesis exceeds 2,500 LUT, the
first cuts are trigger-window generality and the DEVSEL replica decode —
never the passive-only input buffers or the drop counter.

## 8. Host core status and next steps

Done (HOST, A2-1559): format constants, filter/trigger/ring capturer with
no dynamic allocation, deterministic serializer, validating replay decoder
with summary oracle, and deterministic unit/roundtrip tests
(`make -C firmware/wpu-fpga test`).

Not done (separate assignments, owner authorization required where noted):
RTL capture core and pin constraints; synthesis against the budget above;
PHI2 sampling-point selection; host transfer path; physical-bench capture
on the Enhanced //e (bench lease + serial rules apply; `/dev/ttyUSB0` was
not touched by this task); correlation of a bench trace against the
`a2emu65`/MAME oracles.

## 9. Non-goals for v0.1

No bus driving of any kind (§2); no modification of kernel, OS, or apps
guest bytes (this task touches 0 files under `os/` or `apps/`); no
cycle-exact PHI2 modeling in the host core; no claimed relationship
between replay statistics and wall-clock time beyond reconstructed cycles.
