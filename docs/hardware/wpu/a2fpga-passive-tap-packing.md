# A2FPGA Passive-Tap Record Packing & Capture-Window Study (GitHub #18, A2-1871)

Status: **HOST / MODEL only.** No `SYNTH`, no `PHYSICAL`: the BSRAM
block counts are arithmetic over the verified GW2AR-18 budget (46 blocks
× 18 Kbit = 103.5 KiB total, **6 blocks = 13.5 KiB free** in the classic
a2n20v2 build), not a placed-and-routed result. The capture rates are
measured from a real cycle-stepped 65C02 trace and retained
`a2trace_v1` corpora.

Reproduce:

```sh
make -C firmware/wpu-fpga test
./firmware/wpu-fpga/build/test_a2fpga_tap_guest --packing-study \
    --corpus <retained .a2tr> ...
```

## 1. Measured capture rates

Two independent sources:

| Source | cycles / records | `$C000-$CFFF` (IOSEL) | `$C080-$C0FF` (slot I/O) |
|---|---|---|---|
| vrEmu6502 mixed-I/O loop, 200,000 ticks | 177,780 cycles | 22,222 (**12.50%**) | 7,408 (**4.17%**) |
| Retained corpus (A2-1590/1593/1596/1597/1598) | 585 records | 35 (**5.98%**) | 0 (**0.00%**) |

The study program reads `$C0C0` (slot 4 I/O), `$C000` (softswitch) and
`$C100` (slot ROM) every loop; the retained corpus is a short fixture
that never touches `$C080-$C0FF`, which is exactly why the record mix
must be measured per workload rather than assumed.

## 2. Record formats vs the 6-block BSRAM ceiling

| Format | Bytes/rec | Fields | 1,024 rec | BSRAM blocks (2,304 B) | Max in 6 blocks (13,824 B) |
|---|---|---|---|---|---|
| `full8` (current wire) | 8 | cycle u32, addr u16, data u8, flags u8 | 8,192 B | **4** | **1,728** |
| `delta6` | 6 | delta u16, addr u16, data u8, flags u8 | 6,144 B | **3** | **2,304** |
| `slot4` | 4 | delta u8, addr u8 (low), data u8, flags u8 | 4,096 B | **2** | **3,456** |

- **`full8`** is the shipping `a2trace_v1` record and the only format the
  current tap RTL/model emits. A 1,024-record ring costs 4 blocks and
  leaves **2 blocks (4.5 KiB) of margin** under the verified free BSRAM;
  a 1,728-record ring consumes all 6 free blocks.
- **`delta6`** drops the absolute 32-bit timestamp for a 16-bit delta.
  Deltas above 65,535 cycles need an escape rule (e.g. a zero delta
  marker followed by a 32-bit absolute, or a split record); filtered
  gaps accumulate into the next delta, so the escape is rare under the
  I/O filters. 2,304 records in 6 blocks is the densest full-address
  format.
- **`slot4`** assumes a single slot window/page (the high address byte is
  implied by the filter, e.g. `$C0` for `$C080-$C0FF`). It is only valid
  while the address stays inside that page; a slot-7 ROM filter
  (`$C700-$C7FF`) is a different page and would need its own ring. Best
  density (2 blocks for 1,024 records) but the narrowest validity.
- **Block arithmetic:** `blocks = ceil(records × bytes / 2,304)`; the
  six-block budget is `13,824 B`. The existing
  `A2F_TAP_RING_RECORDS_MAX = 1,728` is the `full8` value and stays the
  conservative default.

## 3. Capture-window duration (1.023 MHz 65C02, measured rates)

`window_cycles = ring_records / rate`; `ms = window_cycles / 1023`.

| Filter | Measured rate | 1,024 records (cycles) | ms | 1,728 records (cycles) | ms |
|---|---|---|---|---|---|
| all-bus (every cycle) | 1.0000 | 1,024 | **1.001** | 1,728 | **1.689** |
| I/O-only (`$C000-$CFFF`) | 0.1250 | 8,192 | **8.008** | 13,824 | **13.514** |
| slot-only (`$C080-$C0FF`) | 0.0417 | 24,574 | **24.022** | 41,469 | **40.537** |

Interpretation:

- An **all-bus** 1,024-record ring holds ~1 ms of 6502 time. That is
  enough for an IRQ→RTI window or a single subroutine, not for a boot.
- An **I/O-only** filter stretches the same ring to ~8 ms (1,728: ~13.5
  ms) — the intended mode for softswitch/slot activity studies.
- A **slot-only** filter reaches ~24 ms (1,728: ~40.5 ms) — enough to
  cover a disk-controller transaction burst, at the cost of dropping all
  CPU/RAM cycles.
- Combined with `delta6` (2,304 records), the I/O-only window becomes
  ~18 ms in the same 6 blocks; `slot4` (3,456 records) ~82 ms.

## 4. Recommendation

1. Ship the MMIO wrapper with **`RING_AW=10` (1,024 × `full8` = 4
   blocks, 2-block margin)** as the default; it keeps the tap from
   consuming the last BSRAM the HDMI/Mockingboard baseline might need.
2. Offer `RING_AW=11` (1,728) only as an explicit build option for
   all-bus deep captures; document that it uses all 6 free blocks.
3. Treat `delta6`/`slot4` as **future format work** gated on an escape
   rule and a wire-format version bump; the current `a2trace_v1` contract
   is unchanged.
4. Always report the filter class with a capture: the window is 1 ms to
   40 ms depending on it, and a trace without its filter is not
   interpretable.
