# A2N20v2 SDRAM and BL616 feasibility (GitHub #57 WP4 synthesis)

- **Task:** A2-3935 (WP4 synthesis, zero-PR prep). This document synthesizes
  WP1 (A2-3908, identity/slots/recovery), WP2 (A2-3909, SDRAM budget) and
  WP3 (A2-3910, BL616 SPI throughput), with two mandatory corrections from
  Agent 0 review, verified directly against pinned upstream source.
- **Upstream:** `upstream-cache/a2fpga_core` at
  `8f5a1f2963e851771ae8e0fb652aec7f9f9a93ce` (cached, read-only).
- **Lab evidence tier:** HOST / offline only. Zero hardware access, zero
  flashing, zero JTAG, zero upstream contact, zero MAME boots in WP4.
- **Verdict (preserved from WP3):** NO-GO for continuous BL616 trace or
  filesystem summarization over SPI. GO (owner-gated) for FPGA-only passive
  capture and reduction in fabric, with saturating drop counters and
  fail-closed ownership, generation and bank coherence. Stay-stock MCU is
  the mandatory fallback and is compatible with an FPGA-only feature.

## 1. Correction 1 — Slot 4 is the A2FPGA Multicard (WP1 correction)

WP1 misread `lsslot -v` on `a2e0` (`slot 4 Mockingboard`) as a separate
physical Mockingboard card. That reading is wrong. On `a2e0`, **Slot 4 is
the physical A2FPGA Multicard**, and the `Mockingboard` line is the
Multicard providing the `MB4` Mockingboard personality plus HDMI. There is
no second physical Mockingboard card to arbitrate against.

Upstream virtual-slot evidence (verified in the cached tree):

- `hdl/slots/slots.hex` is `00 00 03 05 02 04 06 01` for slots 0–7, loaded
  by `hdl/slots/slotmaker.sv` (`$readmemh`).
- Card IDs in the Enhanced profile (`a2n20v2_enhanced_profile.vh`, all `1`):
  SuperSprite (1, default slot 7), Mockingboard (2, default slot 4),
  Super Serial (3, default slot 2), Disk II (4, default slot 5),
  Uthernet II (5, default slot 3), ProDOS HDD (6, default slot 6).
- So the Multicard's *virtual* Mockingboard decodes at virtual slot 4,
  which is also the physical slot the card sits in. That is the design,
  not a conflict between two cards.

Corrected virtual-slot and physical-conflict view for `a2e0`:

| Virtual card (ID) | Virtual slot | Physical slot on `a2e0` | Conflict? |
|---|---|---|---|
| SuperSprite (1) | 7 | empty | No |
| Mockingboard (2) | 4 | Slot 4 = the A2FPGA Multicard itself (`MB4` + HDMI) | No separate card; the Multicard is the provider |
| Super Serial (3) | 2 | Slot 2 = physical Super Serial Card | Yes, if the virtual decoder is also enabled; disable one side |
| Uthernet II (5) | 3 | Slot 3 = physical Uthernet II | Yes, if the virtual decoder is also enabled; disable one side |
| Disk II (4) | 5 | Slot 5 = physical SmartPort (A2Pico2) | Yes, if the virtual decoder is also enabled; Apple II slots decode by slot number ($C5xx/$C0Dx for slot 5), not card function — disable virtual slot |
| ProDOS HDD (6) | 6 | Slot 6 = physical A2CoGS | Yes, if the virtual decoder is also enabled; Apple II slots decode by slot number ($C6xx/$C0Ex for slot 6), not card function — disable virtual slot |

Static disable is a profile macro (`A2_FEATURE_* = 0`); dynamic disable is
a coprocessor write of card `0` through the slotmaker reconfig interface.
Disabling a virtual decoder does not affect BASIC or the MB4 bus path.

## 2. Correction 2 — SDRAM word-to-byte accounting (WP2 correction)

WP2 converted 32-bit word ranges to bytes incorrectly (for example it
called words `0x081400..0x17FFFF` about 990 KB, and named a range up to
`0x240000`, which exceeds the fitted device). The table below re-derives
every range from `boards/a2n20v2-Enhanced/hdl/top.sv` in the pinned tree.

Verified addressing facts:

- `PORT_ADDR_WIDTH = 21`, `DATA_WIDTH = 32` (`top.sv:313-314`).
- SDRAM geometry in the `sdram_ports` instantiation: row 11 bits, column
  8 bits, 2 banks (`top.sv:401-404`), i.e. 11+8+2 = 21 address bits.
- Total fitted SDRAM: 2^21 words = 2,097,152 words = **8,388,608 bytes
  (8 MiB)**. Highest valid word address is `0x1FFFFF`. Byte address =
  word address × 4.
- Refresh timer is 15,000 ns (`top.sv:390`); WP2's roughly 1.15% refresh
  overhead figure is retained as an estimate, not a measurement.

Verified regions (word addresses are 32-bit-word offsets, applied per
port inside `sdram_ports` via `PORT_BASE_ADDR`; `top.sv:318-340,361-405`):

| Region | Word base | Byte base | Size / extent | Notes |
|---|---|---|---|---|
| Apple shadow, bank 0 | `0x000000` | `0x000000` | words `0x0000–0x7FFF` | `{bank, a2_addr[15:1]}` shadow |
| MCU private display (reserved, do not allocate) | `0x008000` | `0x020000` | words `0x8000–0xFFFF` | OSD text page at word `0x8200` = byte `0x20800` |
| Ensoniq DOC/GLU | `0x010000` | `0x040000` | base only verified here | `top.sv` comment says "128KB"; that comment does not match the byte offset, so do not size this region from the comment |
| Disk II track windows | `0x080000` | `0x200000` | 2 drives × 8 KiB; drive d at byte `0x200000 + d*0x2000` | Ends at byte `0x204000`, word `0x081000` |
| ProDOS HDD block windows | `0x081000` | `0x204000` | 2 units × 512 B; unit u at byte `0x204000 + u*0x200` | Ends at byte `0x204400`, word `0x081100` |
| Framebuffer (`_fb` build only) | `0x180000` | `0x600000` | Comment-sized at 1.5 MiB in `top.sv:337-339` | Comment-derived end word `0x1E0000`, byte `0x780000`; treat as an allocation reservation, not an RTL-proven endpoint |
| End of fitted device | `0x200000` (exclusive) | `0x800000` (exclusive) | Last valid word `0x1FFFFF` | Any address at or above `0x200000` words is out of range |

Corrected free-space accounting (words are inclusive ranges):

| Build | Free word range(s) | Words | Bytes | MiB |
|---|---|---|---|---|
| Classic / dualrate (no framebuffer) | `0x081100–0x1FFFFF` | 1,568,512 | 6,274,048 | 5.98 |
| Classic, conservative start at WP2's `0x081400` | `0x081400–0x1FFFFF` | 1,567,744 | 6,270,976 | 5.98 |
| `_fb` build, before framebuffer | `0x081100–0x17FFFF` | 1,044,224 | 4,176,896 | 3.98 |
| `_fb` build, after 1.5 MiB framebuffer reservation | `0x1E0000–0x1FFFFF` | 131,072 | 524,288 | 0.50 |
| `_fb` build, both free ranges | as above | 1,175,296 | 4,701,184 | 4.48 |

So WP2 understated classic free SDRAM by roughly 6×: the correct classic
figure is about **5.98 MiB**, not 990 KB. WP2's `_fb` figure of about
4.99 MB is also superseded; with the 1.5 MiB framebuffer reservation the
correct total is **4,701,184 bytes (4.48 MiB)**, split into two
non-contiguous ranges. A flight recorder must not allocate words
`0x8000–0xFFFF`, must stay within the 7-port limit of the 108 MHz
`sdram_ports` arbitration cone, and must budget refresh overhead.

Other WP2 findings retained: the stock `a2n20v2` build instantiates no
SDRAM controller at all, so any SDRAM flight recorder targets only the
Enhanced builds; committed PnR reports show the classic Enhanced build is
BSRAM-tight (44/46 blocks), so a recorder ring may need the dualrate or
`_fb` build, or BSRAM reclamation, proven by a fresh synthesis run
(owner-gated; not done here).

## 3. WP3 throughput proof — why BL616 summarization is a NO-GO

Preserved verbatim from WP3 (A2-3910), re-checked against the pinned RTL
and firmware references it cites:

- BL616 is the SPI master and the FPGA is the slave. Firmware requests
  20 MHz, SPI Mode 1, polled, one byte per `bflb_spi_poll_exchange` call.
  There is no DMA and no interrupt line. The upstream protocol document
  says Mode 0; RTL and firmware agree on Mode 1, so the document is stale.
- The BL616 has **no direct SDRAM access**. Every byte goes through SPI
  XFER SPACE 1, a byte accumulator, a 32-word write FIFO with no full
  check, and a 2-slot read cache, then through `sdram_ports`.
- Throughput bounds for 4-byte bus-event records, header-inclusive:
  at most **615,385 events/s at 20 MHz**, and **123,077 events/s at the
  4 MHz byte deadline** described in the RTL comments. All-cycle capture
  of the 1.023 MHz Apple II bus needs about 1,023,000 events/s, which
  exceeds even the optimistic 20 MHz bound by about 1.66× and the 4 MHz
  bound by about 8.3×.
- The existing 512×32-bit bus-event FIFO (2 KiB) rolls silently over the
  oldest records. It has no timestamp, no drop or overflow counter, no
  programmable address filter, and no bank, owner, generation or sequence
  tag. Every Apple `/RES` clears it.
- Conclusion: **NO-GO** for continuous BL616 trace or filesystem
  summarization as a correctness path. **GO (owner-gated)** for FPGA-only
  passive capture and reduction in fabric, with saturating drop counters
  and fail-closed ownership, generation and bank coherence, degrading to
  software fallback on any fault. The BL616 FIFO remains useful only for
  bounded diagnostic snapshots.

## 4. Bounded offline `ls /bin` trace replay demo (WP4)

Method: a deterministic HOST replay through the lab's existing GitHub #51
flight-recorder model (`firmware/wpu-fpga`, `a2fr_recorder_sample` over
the #18 passive tap ring). No MAME boot, no hardware, no RTL simulation.
The synthetic workload models `ls /bin`: establish a RamWorks bank, then
for each of 40 directory entries write 4 filesystem-buffer records, read
one Slot 5 SmartPort byte and write one `$C080` slot-window byte, with
two invalid (bit-7) bank writes interleaved. The ring capacity is 64
records, so overflow and drop accounting are exercised exactly. The demo
program is scratch-only (not committed); it compiles against the same
sources as the committed host suite, which was also run unchanged.

Exact demo output (both runs byte-identical):

```text
offered=244 captured=244 ring_count=64 overflow_dropped=180 sticky=1
profile.samples=244 bank_changes=2 unknown_bank_writes=2 unknown_bank_accesses=0 io_page=84
slot_reads[5]=40 slot_writes[0]=40 bank_known=1 bank=3
accounting: offered(244) == ring(64) + dropped(180) : EXACT
RESULT PASS
```

Reading of the numbers:

- Exact coherence accounting holds: 244 offered = 64 surviving ring
  records + 180 dropped by overwrite, with the sticky overflow flag set.
  Nothing is silently lost without a counter, which is the property the
  upstream BL616 FIFO lacks.
- Bank coherence: 2 valid bank changes (unknown→3, unknown→3 after the
  invalid write), 2 invalid bit-7 bank writes refused, 0 unknown-bank
  accesses to the `$0200–$BFFF` window, final bank known and equal to 3.
- Slot attribution: 40 Slot 5 reads and 40 `$C080` slot-window writes,
  84 I/O-page events in total (4 bank writes + 40 + 40).
- The committed upstream suite also passes unchanged on this base:
  `build/test_flight_recorder` reports `checks=95 failures=0`.

Limits of the demo: it proves the HOST model's accounting and coherence
contracts on a synthetic workload. It does not prove the upstream FPGA
carries this logic (it does not today), timing closure at 108 MHz, or
physical behaviour. Those remain owner-gated design work.

## 5. Recommendation

1. **GO (owner-gated):** FPGA-only passive capture/reduction on an
   Enhanced build, using the corrected free ranges in section 2, a
   non-blocking write path, saturating drop counters, and fail-closed
   owner/generation/bank/sequence state modelled on the lab's #18/#51
   contracts. Require fresh synthesis and timing evidence before any
   flashing decision; the classic build's BSRAM headroom is the main risk.
2. **NO-GO:** BL616-assisted continuous trace or filesystem
   summarization over the current SPI link and 512-entry FIFO.
3. **Stay-stock MCU** as the mandatory fallback; it neither blocks nor
   enables an FPGA-only feature.

## 6. Draft GitHub #57 summary (for Agent 0 to post)

> WP4 synthesis complete (A2-3935, HOST/offline, zero hardware). Two
> corrections verified against pinned upstream `8f5a1f29`: (1) on `a2e0`,
> Slot 4 is the A2FPGA Multicard itself providing `MB4` Mockingboard plus
> HDMI — there is no separate physical Mockingboard card; (2) SDRAM
> accounting redone in verified 32-bit words: 2^21 words = 8 MiB fitted,
> classic-build free space is words `0x081100–0x1FFFFF` = 6,274,048 bytes
> (5.98 MiB), and `_fb`-build free space totals 4,701,184 bytes (4.48 MiB)
> around the 1.5 MiB framebuffer reservation. WP3's proof stands: BL616
> SPI is 20 MHz Mode 1, polled, no DMA, no direct SDRAM access, capped at
> about 615k events/s (123k at the RTL's 4 MHz deadline) versus 1.023M
> bus cycles/s — NO-GO for continuous BL616 summarization; GO
> (owner-gated) for FPGA-only passive capture with drop counters and
> fail-closed owner/generation/bank coherence. Bounded offline `ls /bin`
> replay through the #51 flight-recorder model: 244 offered = 64 ring +
> 180 dropped (exact), bank/slot counters exact, committed suite 95/95
> checks pass, zero MAME boots. Full report:
> `docs/research/a2n20v2-sdram-bl616-feasibility.md`.

## 7. Evidence labels

- **Proven:** slot map and card IDs (`hdl/slots/slots.hex`,
  `slotmaker.sv`, Enhanced profile); SDRAM bases, widths and geometry
  (`top.sv:313-340,361-405`); free-range arithmetic in section 2; demo
  counters and exact drop accounting (HOST run output above).
- **Tested:** committed `test_flight_recorder` host suite, 95 checks,
  0 failures, on base `ba68ac27`; scratch replay demo, PASS, deterministic
  across two runs. Zero MAME boots, zero hardware runs.
- **Trusted:** WP3 throughput derivations (arithmetic bounds from pinned
  RTL/firmware, not measured SCLK); the 1.5 MiB framebuffer reservation
  (upstream comment, flagged where used); refresh-overhead estimate.
- **Out of scope:** FPGA synthesis/timing of any recorder, MCU firmware
  changes, flashing or JTAG, physical identification of the installed
  `a2e0` Multicard bitstream, upstream contact, and opening a PR (this
  branch is staged locally until a PR slot clears).
