# A2BENCH 1.2: clean 80-column screen init and fast-flash / W5500 transport design

Status: design (A2-2015, HOST only), **applied by A2-2018**: the 1342
branch is folded onto `main` and section 2's patch is in `bench.c`
(compact `fill_text_page()` helper -- the resident window ending at
`$BEFF` had under 100 B spare, and two inline loops overflowed it).
Sections 3-5 remain design only. Nothing here was run on hardware;
the optional MAME smoke was not exercised.

## 1. Where A2BENCH lives, and why 1.1 leaves a stray `|`

`a2bench.bin` is built from `os/maux/a2pxe/bench.c` on branch
`feat/a2-1342-a2bench-by-handoff` (with `a2bench.h`, `bench_crt.S`). That
branch, not `main` (`b285228f`), is where the 1.2 screen patch applies;
`main` has only the ephyra-side `a2bench_boot` / `a2bench_by_handoff`
harnesses and `tools/a2benchctl.py` / `tools/a2flash.py`.

Root cause (HOST evidence, `feat/a2-1342-a2bench-by-handoff:os/maux/a2pxe/bench.c`):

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

Apply in `os/maux/a2pxe/bench.c` on `feat/a2-1342-a2bench-by-handoff`
when that branch folds into `main`. Call `clear_both_pages()` at the top
of the 80-column branch of `screen_setup()`, before the `clear_row()`
loop (the loop then repaints row text over a known-clean page, and
`status_line()` can no longer inherit a foreign byte):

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

Today both a2bench (socket 0) and a2flash (socket 1, UDP 6504) use the
Slot-3 Uthernet II W5100, whose slot comes from the a2pxe netboot block
(`$0380`) and whose per-socket window is 2 KB after reset.

The A2CoGS card in Slot 6 carries a W5500 behind its RP2350 bridge. The
guest does not drive W5500 registers directly; it sends bridge frames
over the card's two FIFOs (`$C080 + slot*16`, payload at most 2048 bytes,
`os/maux/direct/drv/cogs-abi.md`), and the card's firmware owns the
W5500 sockets. A2BENCH 1.2 therefore adds a standalone Slot-6 transport
in the same spirit as `bench_crt.S`'s Slot-5 SmartPort call -- a small
bare-metal shim, not the kernel `cogs.drv` (which is an LC kernel
driver and cannot be linked into a2bench's resident window):

1. Probe: read the ID register (`$A2` at `+5`, never `$FF/$00`), then
   PING. A W5100 in the same slot fails this probe (its `+5` is an
   address byte), so Slot 3 and Slot 6 are distinguishable by
   construction. Resynchronise (CONTROL flush bits) before first use
   and after any timeout, per the CoGS ABI: the FIFOs are not trusted
   to be at a frame boundary, and other firmware (e.g. the kernel
   TIMER_PROBE AppleMouse scan) can leave a partial frame queued.
2. Select transport by capability, in order: Slot-6 W5500 if probe
   passes, else Slot-3 W5100 (current behaviour), else SSC serial.
   Report the choice in a new `BR_INFO` capability bit (bit 5,
   "W5500/CoGS up") next to the existing W5100/SSC bits, keeping
   `a2benchctl.py` able to name the transport it is talking to.
3. Datagram contract the shim must provide, matching what
   `bench.c`/`a2flash.s` already consume from the W5100: open UDP
   socket on local port 6504, send one datagram to (ip, port), receive
   one datagram with a poll timeout, remembering the sender for the
   reply. Frame opcodes for CONNECT/SEND/RECEIVE on the CoGS must be
   taken from the A2CoGS Technical Reference (`docs/hardware/a2cogs/techref.md`
   in the lab directory, outside this repo) at implementation
   time; this design deliberately does not invent opcode numbers.
   The kernel driver's known limitation applies unchanged: the card
   has a small number of client sockets, and a read of one socket
   must not consume another socket's bytes -- the a2bench shim reads
   only its own socket, and a2flash keeps using its own.
4. Failure isolation: with the CoGS card absent or the Ethernet link
   down, Slot-3 W5100 behaviour is byte-for-byte today's behaviour.
   Nothing in the Slot-3 path changes.

## 4. Pipelined fast-flash protocol (compatible with `tools/a2flash.py`)

Current protocol (`tools/a2flash.py`, `os/maux/a2flash/a2flash.s`):
`AF` frames (`type, flags, seq, len, body, crc16`), 1024-byte `D`
datagrams (2 SmartPort blocks), strictly stop-and-wait: the host waits
for each `A` before sending the next `D`, and the Apple answers `A`
*before* writing the blocks. Measured HOST rates for 512 KiB (docs/
architecture/a2pxe.md): 19.5 KB/s CRC-checked, 34.5 KB/s `--no-crc` --
a table CRC-16 costs about 33 cycles/byte at 1.02 MHz, which alone
caps checked throughput near 30 KB/s. A 16 MiB Drive-4 image therefore
takes about 900 s checked (16 MiB at ~19 KB/s) on the model rates,
against a target of < 120 s (needs >= 140 KB/s sustained).

1.2 changes, all behind the existing START handshake so old hosts and
old guests still inter-operate (a host that does not negotiate falls
back to stop-and-wait):

- **Sliding window.** START gains a flags bit (`FL_WINDOW`) and the
  reply gains one byte: max in-flight datagrams the Apple will take
  (W5500: up to 8, bounded by its RX ring and the 2048-byte FIFO
  payload; W5100: 2, bounded by its 2 KB socket window). The host may
  have that many `D` datagrams outstanding; the Apple answers each
  with `A seq` as it is *accepted into its ring*, still before the
  SmartPort write, preserving today's "a failed block write surfaces
  on the next answer" property. Out-of-order or duplicate `seq` keeps
  today's semantics: duplicates re-`A` without rewriting, a gap gets
  `E_SEQ` with the wanted number and the host rewinds (`rewinds`
  counter and 20-rewind cap unchanged).
- **Larger datagrams where the transport allows.** W5500/CoGS payload
  cap is 2048 bytes, so `D` bodies stay 1024 bytes on Slot 6 (4 blocks
  per datagram is *not* possible without exceeding the FIFO payload
  once the 10-byte header is counted -- 1024 data + header fits, 2048
  would not). The win on Slot 6 is the window plus the card-side fast
  path, not datagram size. On Slot 3 the datagram also stays 1024
  bytes; the window is 2.
- **`--no-crc` stays opt-in** and gains a precondition: it may only be
  negotiated when the transport is Slot-6 W5500 (where the offload
  checks the UDP checksum in hardware) or explicitly forced. The
  current "assumed, not verified" W5100 UDP-checksum reliance is not
  silently extended to the windowed mode, where a corrupt datagram
  would be ACKed into the ring before anyone could refuse it. The
  Ethernet FCS still covers the wire in both modes.
- **Credit-based backpressure.** If the Apple ring is full it simply
  does not `A`; the host's existing per-datagram timeout retransmit
  covers loss, and the window bounds how far ahead of the SmartPort
  writes the host can run (window * 2 blocks), so a mid-flash abort
  leaves at most that many unwritten blocks -- reported honestly by
  FINISH's blocks-written count, as today.

## 5. Estimated 16 MiB Drive-4 flash time

16 MiB = 16384 KiB = 32768 blocks = 16384 datagrams of 1024 bytes.
Target < 120 s means >= 136.5 KiB/s end-to-end (data bytes only).

| mode | bottleneck | est. rate | 16 MiB time |
|---|---|---|---|
| 1.1 today, CRC checked, stop-and-wait | CRC (~33 cy/B) + per-datagram RTT in series with SmartPort writes | ~19 KB/s (measured model) | ~900 s |
| 1.1 today, `--no-crc`, stop-and-wait | RTT still serialises wire and card | ~34 KB/s (measured model) | ~480 s |
| 1.2 W5100 Slot 3, window 2, `--no-crc` | SmartPort card write time per block (assumed 3000 cy/block on the model = ~340 blocks/s = ~167 KB/s ceiling) | ~120-150 KB/s | ~110-135 s |
| 1.2 W5500 Slot 6, window 8, `--no-crc` (HW checksum) | SmartPort card write time; wire and CRC offloaded | ~150-167 KB/s (card-bound ceiling) | ~100-110 s |

Honest bounds: the card's per-block time is *assumed, not measured*
(the same caveat as the existing a2pxe.md table), so the < 120 s
target holds only if the real card sustains roughly 3000 cycles/block
or better. If the card is slower, 1.2 still lands at the card ceiling
instead of the CRC/RTT ceiling -- a 5-8x improvement -- but the
< 120 s figure is a target to measure on the bench, not a proven
result. CRC-checked windowed mode on Slot 6 remains available when
the extra safety is worth roughly 30 KB/s of CPU CRC cost.

## 6. Follow-ups (not in this task)

1. Fold `feat/a2-1342-a2bench-by-handoff` into `main`, apply section 2,
   rebuild a2bench, and gate on EMU (chain-boot from Wozix, assert the
   `Commands` row byte-exact) then physical HDMI.
2. Implement the Slot-6 shim (section 3) behind the capability bit;
   HOST-test against the existing CoGS simulator model before bench.
3. Implement windowed `D` in `a2flash.s` + `tools/a2flash.py`
   negotiation; extend `os/maux/a2flash/test/a2flash_test.c` with
   reordered-in-window and ring-full cases; measure cycles/block on
   the simulator to replace the assumed card time.
