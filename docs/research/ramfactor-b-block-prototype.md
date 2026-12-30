# RamFactor 8M 512-byte Block Driver Prototype (GH #78 / A2-4047)

Staged HOST prototype promoted via PR #175 for GH #78. **0 resident kernel
bytes, no resident kernel integration, no hardware access.** The proven a2e0
Slot-7 A2Heaven RamFactor 8M contract (gh#79) is modeled exactly and
exercised by a host mock, a bus-injected block driver, and a cycle-accurate
65C02 benchmark.

## Files

- `sdk/maux/drivers/ramfactor/rf8m_blk.h` / `.c` — driver prototype:
  slot 1..7 validation (never 3), zero-register-write ROM ID probe for both
  DIP-1 modes (byte signatures and CRC-16 `$853F`/`$945A`) with full
  256-byte `$Cn00-$CnFF` marker rejection (`SoftSP`/`A2Pico`/`A2retro` tags
  matching `apps/maux/lsslot_core.h`, plus A2Pico2 CRC `$B67E`), explicit
  SRAM layout guard `rf8m_layout_check()`, extent validation
  (`start_block + num_blocks <= 16384`), read-only default (`-EROFS`),
  chunked 256-byte transfers with fresh ADDRL/M/H seek inside an
  IRQ-masked chunk, and explicit overflow/wrap rejection before any
  register or DATA access.
- `sdk/maux/drivers/ramfactor/rf8m_blk_fast.s` — 65C02 direct-absolute
  `$C0F3` loops: simple byte loop, 4x and 8x unrolled read/write loops
  (one DATA access per byte, no read-modify-write), `rf8m_seek24`, and the
  benchmark driver. 628 B total assembled image including the benchmark
  driver; the six transfer loops alone are smaller.
- `tools/rf8m_mock.h` / `.c` — sparse 4 KiB page-backed 8 MiB SRAM model:
  full 24-bit ADDRL/M/H, auto-increment across every power-of-two boundary,
  bit-23 aliasing (`$800000 -> $000000`), absent-card open bus, **synthetic
  CRC-16-solved 256-byte slot-ROM fixtures matching the observed a2e0
  byte-offset/CRC contract** (DIP-1 ON `$853F` with `$F8=$00`, `$FF=$4E`;
  DIP-1 OFF `$945A` with `$F8=$6F`, `$FF=$DB`; no verbatim ROM data is
  embedded), plus SoftSoftSP/A2Pico/A2Pico2-CRC refusal variants, SRAM
  first-1 KiB media layouts (raw zero, raw `$FF`, host-model ProDOS/RPM
  metadata), read-only default and writable disposable-extent enforcement,
  and IRQ/preemption ADDR clobber outside critical sections.
- `tests/host/test_rf8m_blk.c` — plain and ASan/UBSan HOST unit test.
- `tools/rf8m_cycle_bench.c` — vrEmu6502 cycle benchmark against the exact
  mock at `$C0F0-$C0F3`, separating per-chunk setup (seek + loop overhead)
  from transfer cycles and verifying exact access counts and data.
- `scripts/host-tests.d/test-a2-A2-4047-ramfactor-b.py` — self-contained
  HOST drop-in gate (`# a2-host-only: yes`).

## Measured 65C02 results (1.023 MHz, Phase A: prototype benchmark)

All timing from `tools/rf8m_cycle_bench.c` on cycle-accurate vrEmu6502
(W65C02) with the hardware mock; 512 B blocks are transferred as two
256-byte IRQ-bounded chunks (3 ADDR writes per chunk). Sequential and
random block orders have identical cycle counts in this model (no wait
states). `setup` includes per-chunk table loop, register loads and seek;
`transfer` is the delta.

| Shape | Dir | 512 B total cyc | 512 B transfer cyc | 64 KiB total cyc | 64 KiB transfer cyc/512 B | 64 KiB KiB/s |
|---|---:|---:|---:|---:|---:|---:|
| simple | read | 8,023 | 7,744 | 1,023,788 | 7,744 | 63.951 |
| unroll4 | read | 6,879 | 6,600 | 877,356 | 6,600 | 74.624 |
| unroll8 | read | 6,747 | 6,468 | 860,460 | 6,468 | 76.090 |
| simple | write | 7,513 | 7,234 | 958,508 | 7,234 | 68.306 |
| unroll4 | write | 6,369 | 6,090 | 812,076 | 6,090 | 80.623 |
| unroll8 | write | 6,175 | 5,896 | 787,244 | 5,896 | 83.166 |

- `rf8m_seek24` routine alone: 27 cycles (direct entry to RTS); per-chunk
  seek increment in the benchmark: 32 cycles.
- Per-512 B-block setup at 64 KiB: 32,556 / 128 = ~254 cycles; transfer
  dominates (unroll8 read 6,468 transfer + 254 setup = 6,722 cycles/block
  versus 9,423 firmware cycles/block for the A2-3763 SmartPort cold-read
  ledger, ~15.6 KiB/s). This benchmark is a theoretical direct-port loop
  with a zero-wait-state host model, not a MAME/physical end-to-end path.
- Code size: `rf8m_blk_fast.s` assembled image 628 B including the
  benchmark driver; 0 Bank-59 / resident kernel bytes. Stack use: the six
  transfer loops use no stack; a caller uses 2 B for a JSR return address
  (PLA/PLP not needed because they never touch I).
- Host unit test: 44 checks PASS plain and ASan/UBSan, including all
  boundary blocks (`0,1,127,128,2047,2048,8191,8192,16383`), rejected
  block 16384 / wrap / count overflow with zero hardware I/O and block 0
  untouched, `-EROFS` read-only default, `-ENODEV` on NULL/unopened card,
  sub-extent sentinel isolation, both synthetic a2e0-contract DIP-1
  fixtures accepted with zero register writes/data accesses, full-page
  overlapping SoftSoftSP/A2Pico/A2retro/A2Pico2-CRC refusal, SRAM
  ProDOS/RPM layout guard behavior, non-NULL `copy_in`/`copy_out` fast
  hooks (including 16 x 64 B `layout_check` chunks), and IRQ/preemption
  ADDR clobber with re-seek recovery.

## SRAM media layout guard (A2-4048 red-team fix)

The slot ROM is **not** a layout indicator: the real DIP-1 OFF (Slinky)
capture has `$C7F8 = $6F` (the low target byte of `JMP $CC6F`), while the
DIP-1 ON capture has `$C7F8 = $00`.  `rf8m_open()` therefore performs only
the zero-register-write ROM probe (header `$01/$03/$05/$07`, full-page
`SoftSP`/`A2Pico`/`A2retro` tag scan plus A2Pico2 CRC `$B67E`, then DIP-1
byte/CRC ID) and never inspects SRAM or rejects on ROM byte `$F8`.

RPM partition metadata and ProDOS-like volume signatures live in the
RamFactor **SRAM first 1 KiB (blocks 0..1)**.  After open, callers run the
explicit, read-only `rf8m_layout_check(card, allow_raw_disposable)` probe
(64 B stack chunks, zero DATA writes):

- Read-only cards (`writable == 0`): always allowed (inspection path).
- Writable extent starting at block `>= 2` (non-overlapping with the first
  1 KiB metadata footprint): allowed for explicitly assigned disposable
  regions.
- Writable extent overlapping blocks 0..1 (start block 0 or 1): allowed
  when the first 1 KiB is uniformly raw/erased (all `$00` or all `$FF`);
  otherwise (any unrecognized non-zero ProDOS/RPM metadata) returns
  `-EOPNOTSUPP` unless `allow_raw_disposable` is explicitly set.

## Trusted boundary assumptions (prototype, not physical validation)

- The 256-byte slot-ROM fixtures in `tools/rf8m_mock.c` are synthetic
  CRC-16-solved pages that carry only the observed a2e0 byte-offset/CRC
  contract: header (`$01/$03/$05/$07`), DIP-1 ON (`$853F`, `$F8=$00`,
  `$FF=$4E`) and DIP-1 OFF (`$945A`, `$F8=$6F`, `$FF=$DB`).  No verbatim
  third-party ROM data is embedded; the physical captures remain out-of-tree
  evidence referenced only by byte offsets and CRC-16 values.  Marker tags
  follow `apps/maux/lsslot_core.h` (`SoftSP`, `A2Pico`, `A2retro`, A2Pico2
  CRC `$B67E`).  The HOT/PROM CRC range and polynomial are assumed
  CRC-16/CCITT-FALSE over the full 256-byte page because it reproduces both
  observed CRCs exactly.
- SRAM metadata layout: this prototype models the first 1 KiB as blocks
  0..1 and treats raw only when all 1024 bytes are uniformly `$00` or
  `$FF`; any non-uniform content (host-model ProDOS "PRODOS" tag or RPM
  partition marker) is treated as unrecognized metadata.  Exact physical
  RPM partition-table and ProDOS volume-directory parsing is deliberately
  out of scope and must be confirmed against a real card before guest use.
- The benchmark models zero-wait-state DATA accesses; real 1 MHz 65C02
  execution has the same CPU cycles (I/O reads/writes are 4-cycle absolute
  operations) but card/firmware overhead and interrupt latency are not
  modeled here.

## Physical A/B Plan (NON-EXECUTED — do not touch a2e0 in A2-4047)

1. **Read-only ROM + SRAM metadata capture first:** on an authorized a2e0
   window, capture the Slot-7 `$C700-$C7FF` ROM page via existing read-only
   lsslot/slot dump tooling, hash it, and verify the `$01/$03/$05/$07`
   block header, `$F8/$FA/$FB/$FE/$FF` DIP-1 contracts and CRC-16 match
   (both observed byte-offset/CRC contracts already captured 2026-12-28;
   no ROM data is embedded in the repo); optionally capture SRAM blocks 0..1
   read-only to confirm real RPM/ProDOS metadata shapes. No RamFactor
   register writes in the ROM step.
2. **Zero-write probe check:** boot a dry-run probe that only reads Slot-7
   ROM and reports both DIP-1 modes; compare against the host model and
   confirm no `$C0F0-$C0F3` write occurs (logic analyzer or a conservative
   guest read-only path).
3. **Disposable-extent read/write A/B:** under a fresh bench lease, use a
   disposable region of the 8 MiB card only (never block 0 of any real
   volume); write a 512 B sentinel pattern with the driver at extent edges
   `0`, `16383`, then read back and verify via both driver and host-side
   image dump. Deliberately request block `16384` and verify the driver
   returns `-ERANGE` with zero hardware access and block 0 untouched.
4. **IRQ/preemption measurement:** run a bounded 64 KiB read/write loop on
   real silicon with the 60 Hz timer active, record wall time and verify
   re-seek correctness; compare against the A2-3763 SmartPort ledger and
   the theoretical 76/83 KiB/s direct-port ceiling.
5. **No kernel integration in A2-4047:** any resident integration is a
   separate owner-approved task with full MAME qualification and zero
   Bank-59 growth.
