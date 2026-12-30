# HDK game-port timing markers — HOST reference and bench plan

Status: **HOST design/reference only** for `gh#53` / `P2-GH-53-P2-HDK-GAME-PORT-TIMING-MARKERS`.
The executable reference is `tools/a2gpmark.py` (stdlib only, no MMIO, no
guest bytes) with `tools/test-a2gpmark.py`, one synthetic trace fixture
`tools/a2gpmark-example.trace`, and drop-in test
`scripts/host-tests.d/test-a2-3863-gameport-markers.py` (22 tests, all
HOST-only). No MAME run, Docker, physical hardware, wiring, flashing, serial
port, or remote publication is part of this change. Physical bench work and
any wiring require separate owner authorization.

This note is the bounded first step for the research-priority issue: it audits
the existing game I/O signals and conflicts, selects one non-conflicting marker
pair around a known routine, models ownership/restoration/IRQ interference and
overhead, and gives analyzer/buffering requirements. It does **not** change the
guest kernel, add a device node or syscall, implement the optional GPIO SDK,
or touch stock/fallback paths.

## 1. Signal audit

### 1.1 Board and revision matrix

| Board profile | Game I/O annunciators / strobe | External DE-9 | Notes |
|---|---|---|---|
| Enhanced Apple //e (`apple-iie`, primary) | AN0-AN3 + `/STB` on internal 16-pin DIP | omits annunciators and strobe | AN3 is coupled to DHGR on Rev B; shift-key mod shares PB2 |
| Apple II / II+ (`apple-ii`) | AN0-AN3 + `/STB` on internal 16-pin DIP | not applicable | no DHGR/AN3 video conflict; no Open/Closed-Apple keyboard sharing |
| Apple //c (`apple-iic`) | none | DE-9 subset only | `$C058-$C05F` are IOUDIS-gated mouse/VBL switches or reserved; fail closed |
| Apple IIgs (`apple-iigs`) | none | DE-9 subset only | `$C068` STATE differs; out of primary scope |

The 16-pin internal game I/O connector carries the marker outputs; the IIe
external DE-9 exposes only the switches and paddles (PB0/PB1/PB2 and
PDL0-3, plus +5 V/GND), not AN0-AN3 or the utility strobe. A physical marker
probe therefore requires an internal DIP connection, not the rear DE-9.
Pin and switch mappings were reviewed against MAME 0.285 `apple2e`
(`do_io`) and `gameio` source (read-only; **no MAME run in this task**) and the
Apple IIe Technical Reference Manual linked in `docs/references/INDEX.md`.

### 1.2 Outputs that can act as markers

| Signal | Soft switches | 16-pin DIP pin | Idle/reset | Cost per site | Verdict |
|---|---|---|---|---|---|
| AN0 | `$C058` off/low, `$C059` on/high | 15 | low | `sta $C059` / `sta $C058`: 3 B, 4 cycles each | **selected** window channel |
| AN1 | `$C05A` / `$C05B` | 14 | low | 3 B, 4 cycles each | **selected** second channel |
| AN2 | `$C05C` / `$C05D` | 13 | low | 3 B, 4 cycles each | available; use as edge/toggle channel only |
| AN3 | `$C05E` / `$C05F` | 12 | low | 3 B, 4 cycles each | **rejected on IIe**: DHGR/video conflict |
| `/STB` | any access to `$C040` | 5 | high | `sta $C040`: 3 B, 4 cycles | pulse/event strobe only, not a level |
| PB0-PB2 | `$C061-$C063` bit 7 | 2-4 | input | read only | shared keyboard/game inputs; **not outputs** |
| PDL0-3 | `$C064-$C067` bit 7, trigger `$C070-$C07F` | 6, 10, 7, 11 | analog one-shot | read/trigger | unsuitable as timing markers |

The outputs are 5 V TTL/LS-compatible annunciators. They have **no readback**:
the Apple IIe decodes `$C058-$C05F` as write-style softswitches, and MAME
0.285 changes the addressed annunciator on any access (read or write). Use
`STA abs` so A/X/Y/SP/P are preserved and the intent is explicit; never use a
read to recover marker state and never use read-modify-write instructions
(`INC`/`DEC`/`ASL`/`ROL`) on these addresses (the 65C02 performs two writes,
which would double-toggle/change the marker). `STA $C040` is preferred over
`BIT $C040` for the strobe because `BIT` clobbers N/V/Z and reads the floating
bus. A strobe access occurs on any read or write; MAME only records its event
cycle, not the hardware pulse width.

Board reset clears AN0-AN3 to off/low (MAME 0.285 reset behavior). This makes
low a safe idle level, but does not remove the need for explicit restoration
on routine exits and abort paths.

### 1.3 Conflicts found in existing source and hardware

`python3 -I -B tools/a2gpmark.py audit --repo . --json` scans the source
tree for watched addresses and named aliases (excluding docs, tests,
third_party, tools and build trees). At base `47b1eae4` it reports **260**
findings:

- **AN3, 14 findings** in 4 files: `apps/common/a2.inc` (`SETAN3 = $C05E`,
  `CLRAN3 = $C05F`), `apps/diag/dhgrtest.s`, `apps/video/dhgr.s`, and
  `apps/video/dhrview.s`. On Rev B IIe, AN3 low (`$C05E`) with 80COL+HIRES
  gates the 7 MHz pixel clock for double hi-res; `docs/hardware/dhgr-rev-a-b.md`
  records that Rev A has no AN3/7 MHz gating while Rev B (and later) has full
  DHGR. A2FPGA video may also react to AN3. Even on a Rev A board, reserving
  AN3 is fail-closed because the same image may run on Rev B/A2FPGA and the
  video side effect is not marker ownership.
- **RAMWorks bank select / paddle-trigger alias, 217 findings** at `$C073`
  (for example `os/maux/a2boot/stage2.S`, `os/maux/direct/bulkio.s`,
  `apps/ramworks/*.s`, `emulator/mame/harness.lua`, `internal/prof/memstate.go`).
  The lab uses `$C073` as the RamWorks bank select, so it must not be used as
  an arbitrary paddle trigger; the trigger range `$C070-$C07F` also cannot be
  used as a timing marker.
- **Pushbuttons/modifiers, 8 PB0 + 6 PB1 + 7 PB2 findings** (`$C061-$C063`),
  including `apps/maux/crtblank.c` and `apps/maux/crtblank_core.h`. On the
  IIe, PB0/PB1 are shared between game button 0/1 and Open-Apple/Solid-Apple;
  PB2 is a game button on stock hardware but becomes the Shift key input on
  shift-key-mod IIe hardware (active-low, reads 1 at rest). Pressing Shift
  and paddle button 2 together can short the power supply on a modded IIe.
  These are inputs, not marker outputs. Disconnected switch inputs read 0 in
  MAME; real unconnected TTL inputs can float, so never rely on a pulled state.
- **Paddles, 8 trigger-range findings**: the NE558 one-shots are triggered by
  any access to `$C070-$C07F`; pulse width is analog (0-150 K paddle), subject
  to temperature/capacitance, and not a deterministic marker. The DIP pins
  exist, but the analog one-shots and the `$C073` trigger-address conflict make
  them unusable as general timing channels.
- **Strobe**: no in-tree source use of literal `$C040` was found by the audit;
  the MAME harness watches the entire `$C000-$C0FF` page generically and needs
  no change to observe marker writes. On IIc/IIgs the strobe is not available.

### 1.4 Keyboard, video and board-state hazards

- Shift-key-mod IIe: PB2 is active-low Shift, so PB2 cannot be a marker or a
  safe game button; the tool records the PSU short hazard in every plan.
- Video: AN3 (`$C05E/$C05F`) is rejected on the enhanced IIe in text, hires and
  dhgr modes by `a2gpmark`. On II/II+ (`apple-ii`) AN3 is allowed because
  there is no DHGR gating; this is the only profile where AN3 can be selected.
- IIc/IIgs: `$C058-$C05F` are not game-port annunciators (`ioudis_switches`
  for IIc); the tool refuses annunciator/strobe plan requests and refuses to
  analyze nonexistent marker signals on those boards.
- Paddle trigger `$C073` is the RamWorks bank select in this lab; it is
  classified separately (`RAMWORKS_BANK`) by the audit.

## 2. Selected marker pair and known routine

**Selection (Enhanced //e):** use **AN0** (`$C059` set/high, `$C058`
clear/low, pin 15) as the level-window marker and **AN1** (`$C05B`/`$C05A`,
pin 14) as the second independent channel; **AN2** remains an edge/toggle
channel, **AN3** is rejected, and **`/STB`** (`$C040`, pin 5) is an optional
event pulse at 3 B/4 cycles.

The default plan wraps the known routine **`SCH_SWITCH`** in the maux kernel
scheduler (`src/kernel/sched.s`, carried by the maux patch stack; identified in
`docs/integration/agent1-virtio65-and-markers.md` as the `$C073` write site):
AN0 high at entry, AN0 low at exit. This gives one complete context-switch
window on AN0 while AN1 stays free for an interrupt-masked window or an ISR.
A generic marker site is two conditional stores and changes no registers:

```asm
; Merlin conditional form (off by default; zero bytes in production images)
        DO TRACE_MARKS
        sta   $C059       ; AN0 high: 3 B, 4 cycles; A/X/Y/SP/P unchanged
        FIN
; ... marked routine (SCH_SWITCH) ...
        DO TRACE_MARKS
        sta   $C058       ; AN0 low: 3 B, 4 cycles; A/X/Y/SP/P unchanged
        FIN
```

ca65 form uses `.ifdef TRACE_MARKS` / `.endif`. `a2gpmark.py emit` emits both
forms; the default `asm` form is an unconditional snippet for a dedicated
marker build. The build rule from Agent 1 stands: markers are compiled out by
default, production images contain **zero marker bytes**, and marker-enabled
images are opt-in (the kernel budget check applies to them; ~10 sites of
3 B is 30 B for single-edge sites, while a full wrapper is 6 B). Stock
machines without a marker build continue to boot and run normally, so fallback
is preserved. No guest bytes are generated or changed by this task.

## 3. Ownership, restoration, IRQ interference and overhead

### 3.1 Ownership and restoration model

`tools/a2gpmark.py` implements `GamePortModel`, which fails closed on board/
video conflicts, records each owner per marker line (`reserve`), refuses a
second owner unless it is the same role, tracks reset-low levels, treats reads
as accesses just like MAME, records strobe pulses, and restores every high line
with `restore_all`. Ownership rules:

1. Reserve each marker line statically for one trace role; never share a line
   between firmware, video and two instrumentation users.
2. Never read `$C058-$C05F` to discover the current level (no readback; MAME
   would also toggle it).
3. Start low and clear to low on every normal exit, error exit and panic/
   abort path. Reset clears lines too, but do not rely on reset as the only
   cleanup.
4. Use only `STA abs`; no RMW, no `BIT $C040` where flags/A matter, and no
   trigger access in `$C070-$C07F` except the owned paddle path.
5. Do not select AN3 on an IIe; do not select PB2 as an output on shift-mod
   machines; do not use PB0/PB1/PB2 as markers at all.

### 3.2 Exact overhead and cycle calibration

| Item | Bytes | CPU cycles |
|---|---:|---:|
| Set store (`sta $C059` etc.) | 3 | 4 |
| Clear store (`sta $C058` etc.) | 3 | 4 |
| Complete level wrapper (set + clear) | **6** | **8** |
| Strobe event (`sta $C040`) | 3 | 4 |

All stores preserve A/X/Y/SP/P; they write only the game-port softswitch.
`a2gpmark` defines the wrapper as

```
event_delta_cycles = clear_access_cycle - set_access_cycle
routine_cycles     = event_delta_cycles - 4
```

Why 4: MAME's `@W`/`@R` cycle field is the instruction-start total cycle.
The set `STA abs` occupies 4 cycles before the routine begins, so an event
delta around a routine of R cycles is R + 4. Equivalently, the physical output
stays high through the 4-cycle clear store, so its high width is also R + 4.
The same `-4` calibration applies to the trace fixture and to real MAME
traces. It assumes 4-cycle absolute accesses for both edges (the documented
`sta abs` form); other indexed/indirect forms would need their instruction
cycle count substituted. The formula is recorded in every JSON report rather
than hidden.

HOST oracle: `tools/test-a2gpmark.py` runs the lab's deterministic
`a2emu65` when present. A 2-NOP routine alone executes in 4 cycles; the same
routine wrapped in AN0 stores executes in 12 cycles, so the measured wrapper
delta is **8 cycles**, matching the table. The trace fixture
`tools/a2gpmark-example.trace` has a synthetic 104-cycle AN0 window
(calibrated 100) and an AN1 window containing an IRQ annotation (270 raw,
266 calibrated, `irq_count=1`), plus one strobe event. The fixture is a
format/oracle fixture, not a claimed live MAME capture; the real capture path
is described in section 4.

### 3.3 IRQ interference

A single `sta abs` is atomic, but an IRQ can arrive between the set and clear
stores and extend the high window by the full entry + ISR + return time. The
model and `window_timing(routine_cycles, irq_cycles)` account for this
explicitly:

- `AN0` around an ISR (set after entry, clear before `RTI`) measures ISR
  duration; nested IRQs extend it unless masked.
- `AN1` around an interrupt-masked region should be set **after** `SEI`
  (SEI's effect starts after its own instruction) and cleared **before** `CLI`.
  NMI and `BRK` are not masked by `SEI` and still appear as extensions.
- If measuring ordinary code with IRQs enabled, count `interrupted at`
  annotations in the MAME trace (`irq_count` per window) and add known
  `irq_cycles` when calibrating, or mask the region. Do not silently subtract
  unknown IRQ time.
- The marker's own 8 cycles are additional to the routine and are visible in
  the total span; if the measured interval must exclude them, subtract the
  documented 4-cycle event overhead from the level width after accounting for
  IRQs. `window_timing` returns level high width, calibrated routine cycles and
  total CPU cycles separately.
- External logic analyzers are asynchronous to the 1.0218 MHz CPU clock
  (`CPU_HZ = 1_021_800`, MAME 0.285 `apple2ee`); sampling phase adds up to
  about one sample interval of uncertainty, so compare cycle counts with that
  quantization in mind.

## 4. MAME trace and bench capture plan

### 4.1 MAME trace path (no harness change required)

`emulator/mame/harness.lua` already installs `wpset` on `$C000-$C0FF` and emits
`@W cycles addr data` records when `A2_PROFILE_MEM=io`. `a2gpmark.py trace`
streams those records (plus `@R` for reads, `@S` state snapshots, instruction
lines and `interrupted at` annotations):

```sh
python3 -I -B tools/a2gpmark.py trace tools/a2gpmark-example.trace --json
# optional subset:
python3 -I -B tools/a2gpmark.py trace TRACE --signals AN0,AN1,STROBE --json
```

The analyzer decodes `$C058-$C05F` as AN0-AN3 levels (including reads, matching
MAME 0.285) and `$C040` as a strobe event, builds windows per level signal,
computes raw and calibrated cycles, counts IRQ annotations inside each window,
and reports duplicate sets/unmatched clears/open-at-end states instead of
silently guessing. It ignores accesses outside the game-port marker range and
fails closed (exit 2) on malformed event lines or signals unavailable on the
selected board. A real marker-build MAME trace should be captured by the
normal EMU workflow after the guest marker build exists; that run is outside
this HOST-only task.

### 4.2 Buffering, voltage and analyzer requirements

- **Voltage/electrical:** AN0-AN3 and `/STB` are 5 V TTL/LS-level outputs.
  Use a 5 V-tolerant buffer/level shifter (for example 74LVC245 or 74AHCT125
  powered appropriately) and a common ground before any 3.3 V analyzer, Pico
  or Pi input. Do not drive 5 V directly into 3.3 V-only inputs; do not load
  an annunciator with LEDs, relays or low-impedance circuits; keep probe
  ground leads short and terminate unused analyzer channels.
- **Connector:** use the internal 16-pin game I/O DIP (AN0 pin 15, AN1 pin 14,
  AN2 pin 13, AN3 pin 12, `/STB` pin 5, GND pin 8, +5 V pin 1); the rear DE-9
  omits the annunciators and strobe. Any physical adapter/wiring is an
  owner-authorized bench action, not part of this task, and must be checked
  against the exact board revision (Rev A vs Rev B and shift-key mod) first.
- **Analyzer (Zeroplus LAP-C 16032, 32 K samples/channel):** at 2 MHz sampling
  the capture is 32,768 / 2,000,000 = **16.384 ms**, which barely resolves a
  ~1.02 MHz CPU cycle; at 200 kHz it is **163.84 ms** but can miss a ~1 us
  strobe pulse. Trigger on AN0 rising edge (or AN1 rising edge for a masked
  window), use single-shot/transitional storage or compression if available,
  and capture one context switch or a few hundred interrupts rather than a
  whole session. For strobe width/edge qualification use the higher sample
  rate or specialized pulse-width capture; MAME trace only reports access
  cycles, not the analog pulse width.
- **Optional physical comparison plan (deferred until owner authorization):**
  (1) verify AN0/AN1 read/reset low with no marker build; (2) load a marker
  build of the chosen routine; (3) compare AN0 high width against the
  calibrated MAME trace in CPU cycles (allow ±1 sample interval plus known IRQ
  content); (4) verify AN1 masked-window width and absence of AN0 inside it
  during a fork blackout; (5) confirm a strobe event is visible at the chosen
  sampling rate; (6) record exact board revision, shift-mod state, probe
  ground and analyzer settings. No flashing, wiring or live hardware change is
  authorized or performed by this task.

## 5. Reproduce and verify (HOST)

```sh
python3 -I -B tools/a2gpmark.py audit --repo . --json
python3 -I -B tools/a2gpmark.py plan --json
python3 -I -B tools/a2gpmark.py emit --marker AN0 --op wrapper --syntax merlin
python3 -I -B tools/a2gpmark.py emit --marker STROBE --op pulse --json
python3 -I -B tools/a2gpmark.py trace tools/a2gpmark-example.trace --json
python3 -I -B tools/test-a2gpmark.py
scripts/test-trunk-ci.sh --host-only
```

Expected HOST evidence: all 22 tests pass (hardware tables, conflicts,
bytes/cycles, plan, model ownership/restoration, trace parsing/IRQ/strobe,
repo audit, CLI fail-closed exits, and `a2emu65` +8-cycle oracle when the
binary is available); `scripts/test-trunk-ci.sh --host-only` passes on the
exact candidate head with zero MAME/emulator runs. The 22-test suite and the
drop-in are pure host tests (`# a2-host-only: yes`).

## 6. Truth labels, sources and open items

- **HOST verified:** `a2gpmark.py` tables/catalog, byte emission, conflict
  fail-closed behavior, model ownership/restoration, trace fixture oracle,
  source audit, CLI exit codes, `a2emu65` cycle delta, host gate.
- **MAME 0.285 source/model verified (read-only, no MAME execution here):**
  annunciator address decode/any-access behavior, reset-low state, IIc IOUDIS
  distinction, game-port pin/input semantics, `@W` timestamp convention from
  the existing harness/proftest trace, paddle trigger and `$C073` RamWorks
  usage.
- **Reference-linked (not physically re-measured here):** Apple IIe Technical
  Reference Manual (in `docs/references/INDEX.md`), `docs/hardware/dhgr-rev-a-b.md`
  for Rev A/B DHGR and AN3, `docs/integration/agent1-virtio65-and-markers.md`
  for the Zeroplus capture constraint and prior marker plan,
  `emulator/mame/harness.lua` for the `$C000-$C0FF` watchpoint trace.
- **Open/deferred:** physical board-revision and probe qualification,
  actual logic-analyzer capture and voltage/level-shifter wiring, exact strobe
  pulse width, A2FPGA game-port loading/video reaction, a real marker-build
  MAME trace from Agent 6, and the optional GPIO SDK. This note does not close
  the physical `TRACE_MARKS`/Zeroplus backlog rows; it supplies the HOST
  reference, conflict model and calibrated capture plan for that work.
