# A2BENCH 1.2: clean 80-column screen init and fast-flash / W5500 transport design

Status: **A2BENCH 1.2 screen fix applied on `main`** (A2-2015 design;
A2-2018 patch `3a5a35b0`, realinit gate `4d2cef7b`) and the **host fast-flash
mode implemented** (A2-2037/A2-2046/A2-2069, hardened A2-2287/A2-2428/A2-2464); the Slot-6 W5500/CoGS transport
is **design + host reference/tests** (A2-2201, corrected in
[a2cogs-slot6-transport.md](a2cogs-slot6-transport.md)), and the guest Slot-6
shim plus guest windowed `D` negotiation remain follow-up work. No hardware or
MAME boot was run for this design. `a2bench.bin` builds reproducibly from
`main` (12,826 B at the A2-2201 check); see `scripts/test-a2bench.sh`.

## 1. Where A2BENCH lives, and why 1.1 leaves a stray `|`

`a2bench.bin` is built from `os/maux/a2pxe/bench.c` (with `a2bench.h`,
`bench_crt.S`). The original `feat/a2-1342-a2bench-by-handoff` branch was
folded onto `main` by A2-2018, so the 1.2 screen patch and the
`scripts/check-a2bench12-realinit.py` gate are present on the main tree.

Root cause (HOST evidence, `os/maux/a2pxe/bench.c` at the 1342 branch point):

- `screen_setup()` sets 80STORE (`$C001`) and then clears rows 0-23 through
  `clear_row()` -> `put_cell()`. `put_cell()` switches columns with
  `PAGE2ON` (`$C055`) for even columns and `PAGE1ON` (`$C054`) for odd
  ones, and the odd-column path does not select PAGE1 explicitly at all;
  it relies on the previous even-column write having left PAGE1 selected.
- `$C054/$C055` are the *display* page switches. CPU access to Aux RAM is
  `RAMRD $C003` / `RAMWRT $C005` -- which is what a2bench's own
  `bench_crt.S` uses for its aux peek/poke trampoline (`$C003/$C005` on,
  `$C002/$C004` off, executed from the stack page because RAMRD also
  redirects instruction fetch from `$0200-$BFFF`).
- So `bench.c`'s screen code conflates the two mechanisms. It works when
  the loader left `RAMWRT` on (the a2pxe entry path), and fails when entry
  state differs -- exactly the Wozix chain-boot case (`bye -u 1`, live
  HDMI 2026-12-19 12:23 CST): `RAMWRT` is back on Main, `clear_row()`
  writes even and odd columns alike to Main, and the Aux display page
  keeps Wozix bytes. The even columns display Aux, so one leftover byte
  shows as the stray `|` on the `Commands` row (`status_line()` row 7).
- A second latent hole: nothing resets the RamWorks bank (`$C073`). If
  Wozix leaves a non-zero bank selected, CPU Aux writes land in that
  bank, not in the bank-0 Aux page the video hardware displays.

This was reproduced on HOST before the fix was written: a probe running
only the `$C054/$C055` sequence in `a2emu65` left pre-seeded Aux bank 0
bytes untouched (`aux0=False`), while Main cleared.

## 2. The 1.2 screen-init fix (exact patch for `bench.c`)

The patch below was applied in `os/maux/a2pxe/bench.c` by A2-2018
(`clear_both_pages()` at the top of the 80-column branch of
`screen_setup()`, before the `clear_row()` loop; the loop then repaints
row text over a known-clean page, and `status_line()` can no longer
inherit a foreign byte). The current source uses a compact
`fill_text_page()` helper to fit the resident window:

```c
/* A2BENCH 1.2: clear BOTH text pages linearly, bank 0, before any row
 * drawing. PAGE1/PAGE2 ($C054/$C055) select the display page; CPU writes
 * to Aux need RAMWRT ($C005). The clear is write-only, so RAMRD stays
 * off and instruction fetch from >= $0200 is never redirected to Aux
 * (the trap bench_crt.S works around with its stack-page trampoline). */
static void clear_both_pages(void)
{
    volatile u8 *p;
    IO(0xC073) = 0;             /* RamWorks bank 0 */
    IO(0xC001) = 0;             /* 80STORE on */
    IO(0xC055) = 0;             /* PAGE2 display: Aux $0400-$07FF */
    IO(0xC005) = 0;             /* RAMWRT on: CPU writes Aux */
    for (p = (volatile u8 *)0x0400; p < (volatile u8 *)0x0800; p++)
        *p = 0xA0;
    IO(0xC004) = 0;             /* RAMWRT off: CPU writes Main */
    IO(0xC054) = 0;             /* PAGE1 display: Main $0400-$07FF */
    for (p = (volatile u8 *)0x0400; p < (volatile u8 *)0x0800; p++)
        *p = 0xA0;
}
```

Two supporting changes in the same patch:

- `put_cell()`: select PAGE1 explicitly before the odd-column write
  (`PAGE1ON = 0;` then the store), instead of relying on the previous
  even-column write. Same for the 40-column path's entry state.
- `have_aux()`: it probes by toggling `$C054/$C055` and storing to
  `$0400`. Under the semantics above that probes the display latch, not
  CPU Aux writability. Probe with `RAMWRT`/`RAMRD` the way
  `bench_crt.S` does, and restore Main on every exit path.

Verification: `scripts/check-a2bench12-screenemu.py` (this branch)
assembles the sequence above, runs it in `a2emu65` against junk seeded
in Main (`$FF`), Aux bank 0 (`$7C` = `|`) and Aux bank 3 (`$5A`), and
asserts both pages are `$A0`, bank 3 is untouched (the `$C073=0` reset
confines the clear), and CPU writes are back on Main at halt. Result:
`check-a2bench12-screenemu: PASS`. The guest-side EMU/physical gate
(chain-boot from Wozix, screenshot the `Commands` row) is follow-up
work, not run here (0 MAME boots by brief).

## 3. Slot-6 A2CoGS W5500 transport, alongside Slot-3 W5100

The original A2-2015 sketch assumed a Slot-6 UDP `CONNECT/SEND/RECEIVE` opcode
set. The card's Technical Reference (firmware 1.51) does **not** expose UDP or a
receive opcode: A2CoGS is an RP2350/W5500 bridge whose bus interface is sixteen
I/O registers plus a frame FIFO, with sockets 0..3 as outbound TCP only
(`CONNECT $10`, `SEND $11`, `DATA $91`, `CLOSE $12`; 2048-byte host payload,
1024-byte DATA events, no listen/accept). The corrected design is in
[a2cogs-slot6-transport.md](a2cogs-slot6-transport.md):

- Probe Slot 6 first (ID `$A2`, steady VERSION not `$00/$FF/$A2`, STATUS not
  `$FF`, then PING `NET` cap), resynchronise the FIFOs before first use and
  after any timeout/parse error, and fall back to Slot-3 W5100 unchanged when
  the probe fails (then Slot-2 SSC).
- Carry the existing self-delimiting AF frames over one CoGS TCP stream
  (AF-over-CoGS-TCP): host acts as TCP listener, the card connects with
  `CONNECT`, `SEND` carries at most 2047 data bytes, `DATA` events carry at most
  1024 bytes, and the AF length/CRC-16 separates frames across TCP coalescing;
  a2bench's `A2` frames have the same shape.
- Host side is implemented as `tools/a2flash.py --cogs` (`CogsApple`/`AfStream`);
  the probe/wire/card model is `tools/a2cogs_slot6.py`. The 65C02 guest shim and
  `BR_INFO` capability bit 5 (`CAP_COGS`) remain future guest work, and the
  resident A2BENCH window has under 100 B spare, so its size/ABI placement must
  be planned explicitly.

## 4. Pipelined fast-flash protocol (implemented on the host side)

The host `tools/a2flash.py` now has:

- `--window N` (1..32, default 1): up to N data datagrams in flight; a clean
  link keeps the window full because the Apple ACKs before writing. `E_SEQ`
  drives rewind recovery; two rewinds narrow the window to one. A stalled window
  fails closed after `--retries` rounds (exit 3, A2-2069).
- `--no-crc`: opt-in START flag 2; the Apple may refuse it and the host retries
  CRC-checked. It relies on the transport checksum and is not silently enabled
  for windowed mode; `--cogs` keeps the same explicit flag.
- `--fast` (A2-2351): one-flag selector for the verified fast path above —
  `--no-crc` plus `--window 8`. An explicit `--window N` in any accepted
  spelling (`--window N`, `--window=N`, or an abbreviation such as `--win N`)
  overrides the window only; `--fast` never enables itself and the default
  (no `--fast`, no `--no-crc`, `--window 1`) remains the CRC-verified
  stop-and-wait path unchanged. The Unit-1 `--allow-unit1` gate and all
  numeric validation still fire before any datagram is sent.
- `--stats`: sent/resent/waits/rewinds/window/CRC summary.
- `--json` (A2-2464): one deterministic result object on stdout (progress on stderr; schema
  `a2flash-result-v1`; requested/effective window and no-CRC fields, no elapsed-time values);
  runtime refusal/error paths emit a single `ok:false` object with the same exit codes, the
  requested/effective mode and sent/resent/rewinds progress; CLI/validation errors (including
  the Unit-1 gate) emit a single `ok:false`, `status: "invalid"` object with exit 2. Option
  scanning stops at `--`, so a literal `--json` image operand after `--` is not an option; an
  accepted prefix such as `--js` sets JSON mode and frames validation errors identically.
- Fail-closed host validation: `--timeout` finite, > 0 and <= 300 s, `--retries` 1..1000,
  `--window` 1..32, `--port` 1..65535 and `--unit` 1..127 are checked before any datagram; an
  `E_SEQ` target must name an already-sent datagram; `--allow-unit1` sets `FL_UNIT1` only for
  unit 1. A2-2464 also rejects empty/whitespace/invalid `--host` and `--bind` values (each
  must be a non-empty printable ASCII token) and a `--bench` value that is not a printable
  `HOST:PORT` with port 1..65535, all before opening the image, binding a listener, or sending
  a datagram.

The guest `os/maux/a2flash/a2flash.s` still has the original stop-and-wait DATA
handler with `FL_UNIT1`/`FL_NOCRC`; it does not yet implement a `FL_WINDOW`
START flag, in-flight acceptance, or the guest Slot-6 shim. The host window
tests use a scripted Apple, so they verify the host protocol and fail-closed
behaviour, not real W5100/W5500 RX-ring capacity. Host tests are 11
A2-958 tests + 43 fast tests (`scripts/test-a2flash-fast.py`, A2-2037/A2-2046/
A2-2069/A2-2226/A2-2257/A2-2287/A2-2351/A2-2373/A2-2401/A2-2428) + 21 A2-2464
regressions (`tools/test-a2flash-w5500-regressions.py`: strict `--`/`--json`/endpoint
validation, fast/window/no-CRC framing fallback, short-answer/timeout fail-closed,
a2flash framing/stream boundaries and CoGS/W5500/A2BENCH probe wiring) + the CoGS host tests (`tools/test-a2cogs_slot6.py`, 27 tests, A2-2201/A2-2250/A2-2401/A2-2428) + W5500 host tests (`tools/test-a2w5500.py`, 16 tests, A2-2250/A2-2428/A2-2464).

## 5. Estimated 16 MiB Drive-4 flash time

The table from A2-2015 remains a **model estimate, not a bench measurement**:
the SmartPort card write time is assumed (3000 cycles/block is not measured), and
Slot-6 CoGS is a TCP stream, not a hardware UDP offload. On Slot-3 W5100 the
host window removes most RTT serialisation, but the guest's per-datagram CRC and
single-datagram event loop remain limits until the guest window path is built.

| mode | bottleneck | est. rate | 16 MiB time |
|---|---|---|---|
| 1.1 stop-and-wait, CRC checked | CRC + per-datagram RTT + SmartPort writes | ~19 KB/s (model) | ~900 s |
| 1.1 stop-and-wait, `--no-crc` | RTT still serialises wire and card | ~34 KB/s (model) | ~480 s |
| host window + `--no-crc` (guest stop-and-wait today) | guest CRC/loop remains; host window alone is not end-to-end | not yet measured | not proven |
| future guest window / Slot-6 CoGS TCP | SmartPort write time (assumed 3000 cy/block = ~167 KB/s ceiling) | ~120-167 KB/s if card-bound | ~100-135 s target |

## 6. Follow-ups (not in this task)

1. ~~Fold `feat/a2-1342-a2bench-by-handoff`, apply section 2, gate screen
   init~~ — landed (`3a5a35b0`, `4d2cef7b`); `a2bench.bin` builds reproducibly
   and both `check-a2bench12-screenemu.py` and `check-a2bench12-realinit.py`
   pass on `main`. Physical HDMI/EMU smoke remains a bench/follow-up gate.
2. Implement the Slot-6 CoGS guest shim behind the proposed `BR_INFO` bit 5;
   host wire/reference tests are done in A2-2201 (`tools/a2cogs_slot6.py`,
   `tools/test-a2cogs_slot6.py`, `tools/a2flash.py --cogs`). A2BENCH
   `a2benchctl.py` Slot-6 host support and the guest shim remain.
3. Implement `FL_WINDOW`/in-flight ring negotiation in `a2flash.s`, extend
   `os/maux/a2flash/test/a2flash_test.c` with reordered-in-window/ring-full
   cases, and measure cycles/block on the simulator or bench to replace the
   assumed card time. The host `--window`/`--no-crc` fast mode (including the
   A2-2069 fail-closed fixes) is already on `main`.
