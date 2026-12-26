# A2Pico2 Slot-1 executable IOSEL ROM experiment (gh#50 / A2-3798)

Status: bounded prototype, HOST-tested plus one MAME model smoke.
**Not flashed**, no `/dev/ttyUSB0` access, no physical-card changes. The
default `pico-slot1` and `pico-slot1-armed` images remain DEVSEL-only and
never drive IOSEL; the template is compiled only with
`-DWPU_A2PICO2_SLOT1_EXEC_ROM=1` (`make pico-slot1-exec`, never flashed by
automation).

## Answer in one paragraph

Yes, Slot 1 can return a computed result as 65C02 instructions without
DMA, for a deliberately tiny **bounded** template at `$C180-$C186`:
`A9 aa A2 xx A0 yy 60` (`LDA #aa / LDX #xx / LDY #yy / RTS`). With
INTCXROM off, the card drives those seven bytes on IOSEL read cycles only,
the CPU executes them, and RTS returns to the caller. The experiment is
not a useful replacement for the existing DEVSEL FIFO/result registers:
for three result bytes the ROM path costs 18 guest cycles vs 12 for three
inline FIFO reads (or 16 for the four CRC32 result registers), adds an
expansion-ROM latch side effect and needs INTCXROM handling plus a
presence probe on stock machines. **Recommendation: no-go** for adopting
executable Slot ROM as the WPU result path; generated blitters only merit
a separate future design after capability negotiation and bench timing
measurement.

## Bus contract and address visibility

The standard A2Pico2 routes DEVSEL, IOSEL and IOSTROBE to the single ENBL
pin (GPIO 26), so the card identifies a cycle by ENBL active plus the
latched A0..A11 (`addr12 = pico & 0x0FFF`) and R/W. Addresses below are
the full guest address and the latched 12-bit value:

| guest window | latched `addr12` | this prototype |
|---|---|---|
| Slot 1 DEVSEL `$C090-$C09F` | `0x090-0x09F` | unchanged fast-plane registers (DEVSEL hot path) |
| Slot 1 IOSEL `$C180-$C186` | `0x180-0x186` | **only** these seven read cycles drive the template |
| Slot 1 IOSEL `$C100-$C17F`, `$C187-$C1FF` | rest of `0x1xx` | never driven; stock floating bus |
| Expansion ROM `$C800-$CFFF` | `0x800-0xFFF` | never driven (no IOSTROBE response) |
| write cycles anywhere | any | never driven by the card |

`WPU_S1ROM_BUS_ADDR` is `$C180`; `WPU_S1ROM_ENTRY_ADDR` and the module's
`addr12` parameters use the hardware latched value `0x0180`. The card
does not answer `$C100`, so it still cannot present a boot signature and
remains non-booting.

The template validator accepts only the exact 7-byte sequence above with
fixed opcodes at offsets 0, 2, 4 and 6 (`0xA9, ?, 0xA2, ?, 0xA0, ?, 0x60`);
the three immediate bytes are data, never opcodes. Arbitrary payloads,
longer templates and malformed snapshots are rejected. The card never
writes guest memory; it only supplies instruction/operand fetch bytes.

The optional build does not add a CAPS bit (CAPS stays `0x1F`) because
there is no production runtime publication endpoint yet; guest software
must opt into the experimental image by build identity, and a production
feature would need an explicit capability/version handshake. Absent-card
fallback is mandatory: probe DEVSEL `ID0='W'`/`ID1='P'` (and capability
bits in a production design) before `JSR $C180`; without the card `$C180`
floats and executing it is unsafe.

## Snapshot publication and pinning

`firmware/wpu-rp2350/src/wpu_a2pico2_slot1_rom.c` owns two complete
snapshot banks and an active/pending state machine:

- `publish()` validates a complete template and writes an inactive bank.
  Unpinned: it swaps active immediately. Pinned: it becomes pending; a
  newer publication while pending replaces the pending bank. Rejected
  publications never disturb active or pending state.
- Reading `$C180` (offset 0) sets a single-bit `pinned` flag; reading
  the RTS opcode at `$C186` clears it. The active bank is never edited
  while pinned. A reference-counted `pin_depth` is deliberately NOT
  used: the expansion bus has no instruction-boundary signal and
  W65C02S IRQ/NMI entry performs two dummy bus reads of PC without
  incrementing PC, so a counter leaks (+2, wedging publication until
  reset) on an IRQ at PC=$C180 and drops early (committing over a
  suspended outer caller) on an IRQ at PC=$C186. The flag is
  idempotent under repeated/stray reads and self-heals at the next
  `$C186` read; an early clear by a dummy `$C186` read is unobservable
  because all immediates are already fetched and the remaining byte is
  the fixed `0x60` in every snapshot.
- **Caller precondition (mandatory): hold SEI across `JSR $C180`.**
  Canonical shape `PHP / SEI / JSR $C180 / PLP` costs +3+2+4 = 9 guest
  cycles over the bare call (bare `SEI ... CLI` only when the caller
  knows IRQs were already enabled). This keeps IRQ handlers out of the
  template mid-call; NMI cannot be masked, hence the self-healing flag.
- The pending snapshot commits when a pinned call reads the RTS opcode
  at `$C186`; that reply byte still comes from the old snapshot, and
  the next call enters the new snapshot. Because RTS is the final ROM
  byte of the template, no instruction fetch can observe a mixed
  snapshot.
- Reset clears the pin, drops pending state and restores the fixed
  baseline template `A9 11 A2 22 A0 33 60`.
- The wrapper's cold IOSEL path reuses the DEVSEL stale-reply guard
  (unchanged epoch, ENBL low, no newer address in RX FIFO) before
  `a2pico_putdata`; a dropped late cycle never advances snapshot state.
- `publish()` is a single-context host API in this prototype; there is no
  runtime publication endpoint, and wiring Core 0 publication would need a
  cross-core handshake/barrier before touching the banks.

The default/armed builds compile none of this state or drive path; the
DEVSEL hot path remains the same instruction sequence.

## Softswitch, reset and absent-card findings

- **INTCXROM.** With INTCXROM on (`STA $C007`), `$C180` comes from the
  internal ROM: the card sees zero read cycles, cannot pin or commit a
  snapshot and cannot select the expansion latch. Clearing INTCXROM
  (`STA $C006`) makes the template visible again. Wozix's canonical
  kernel state is INTCXROM off, so a normal call has zero setup cost if
  that state is guaranteed; arbitrary callers should check `$C015` bit 7
  and save/restore it.
- **Expansion-ROM latch.** Any read of `$C180` is an IOSEL read and points
  the //e expansion-ROM latch at Slot 1. This card never drives
  `$C800-$CFFF`, so a subsequent expansion-window read gets the floating
  bus instead of the previously selected slot's ROM. Preserving unrelated
  software costs an explicit `BIT $CFFF` (`CLRROM`, 4 cycles) or a prior
  slot-ROM reselect.
- **Reset.** The upstream `a2_reset` path releases D0..D7. The reset IRQ
  handler does NOT touch `g_rom` (Core 1 owns it; mutating it from IRQ
  context raced Core 1's exec read cycle): it only bumps the atomic
  `g_epoch`. Core 1's exec read cycle lazily resets `g_rom` when its
  `g_rom_epoch` shadow differs, and re-verifies the epoch (reset IRQ
  masked on Core 1) immediately before `a2pico_putdata`. The first cycle
  latched across the reset edge has a pre-reset epoch and is dropped;
  the next call sees the fixed baseline. Host wrapper tests cover reset
  while pinned with a pending publication, and reset restoring fixed
  bytes.
- **Absent card / mapping.** A guest probe checks `$C090/$C091` (`'W'`,
  `'P'`); absent cards take a stock fallback path with zero card reads.
  With INTCXROM on, the host model's internal ROM sentinel returns its own
  `A/X/Y`, proving the card was not accessed.

## Cycle measurements (65C02 host simulator)

Measured with vrEmu6502 (`CPU_W65C02`) in
`tests/test_wpu_a2pico2_slot1_rom.c`; the guest program, entry and halt
addresses are fixed in that test so the numbers are reproducible from the
line printed by `make -C firmware/wpu-rp2350 test-plain`. Cycles include
the caller's `JSR`/`RTS` where shown and exclude any surrounding kernel
dispatcher.

| guest path | cycles | notes |
|---|---:|---|
| RAM code `JSR $0400` + `LDA/LDX/LDY #imm` + `RTS` | 18 | same bytes as template, no card reads |
| Slot ROM `JSR $C180` bounded template + `RTS` | 18 | 7 IOSEL read cycles; sets expansion latch to Slot 1 |
| Slot ROM + `BIT $CFFF` (`CLRROM`) | 22 | restores expansion latch |
| Slot ROM defensive save/clear/restore | 40 | `LDA $C015; PHA; STA $C006; JSR $C180; BIT $CFFF; PLA; BPL skip` with INTCXROM originally off |
| Same defensive sequence with INTCXROM originally on | 43 | adds restore `STA $C007` |
| 3 inline FIFO reads (`LDA $C096` x3) | 12 | no subroutine call |
| 4 inline RESULT-register reads (`$C09A-$C09D`) | 16 | CRC32 scalar |
| 3 FIFO reads behind a `JSR`/`RTS` helper | 24 | same caller shape as the ROM template |
| Typical 32-byte FIFO drain loop | 513 | `LDY #0 / LDA $C096 / STA $0500,Y / INY / CPY #32 / BNE` |

The template only beats a FIFO helper by 6 cycles; inline FIFO/register
reads are faster for the actual 3/4-byte results, and latch/INTCXROM
restoration makes the ROM path slower still. A generated unrolled blitter
would need 4-5 bytes of Slot-1 code per result byte (`LDA #imm` + `STA`
pair) before validation/branch overhead: a 32-byte SHA-256 result alone
would need 128-160 bytes, consuming the whole `$C180-$C1FF` page region
with no room for a template entry/RTS if started at `$C180`, and it
would depend on fixed destination addresses and a much larger snapshot
validation surface. The existing 513-cycle FIFO loop is already simple
and bounded; a blitter is not credible without a separate design and
real-workload amortization proof.

## Evidence and reproduction

- HOST plain + ASan/UBSan: `make -C firmware/wpu-rp2350 test` (includes
  `test_wpu_a2pico2_slot1_rom` 258 checks, exec wrapper variant 1396
  checks, and the default/armed suite proving unchanged DEVSEL-only
  behavior). The test line prints the cycle table above.
- Build wiring: `PICO_SDK_PATH=... make -C firmware/wpu-rp2350
  pico-slot1-exec` linked `wpu-rp2350-a2pico2-slot1-exec.uf2` cleanly (cross-build only; not flashed).
- Bounded MAME model smoke (one `-nothrottle` `apple2ee` boot, read taps
  only, no card firmware):
  `scripts/test-a2-3798-slot1rom-mame.sh` loads
  `emulator/mame/slot1rom-model.lua`, taps Slot-1 DEVSEL ID and
  `$C180-$C186`, plants a probe at `$0300`, and expects `PASS` with
  `ID=5750 A=11 X=22 Y=33 status=00 reads=7`.
- MAME models the guest-visible read behavior and RTS return, not RP2350
  cold-path latency; the host simulator measures guest cycles, not
  RP2350 pad timing. The cold IOSEL path has only been logically tested;
  before any physical enable, its latency must be measured on the bench
  with the existing DWT/selftest method (a 6502 cycle is ~205 RP2350
  cycles at 200 MHz, so the path has ample nominal budget, but that is
  not a timing-closure measurement).

## Files

- `firmware/wpu-rp2350/include/wpu_a2pico2_slot1_rom.h`
- `firmware/wpu-rp2350/src/wpu_a2pico2_slot1_rom.c`
- `firmware/wpu-rp2350/pico/main_a2pico2_slot1.c` (opt-in cold IOSEL path)
- `firmware/wpu-rp2350/tests/test_wpu_a2pico2_slot1_rom.c`
- `firmware/wpu-rp2350/tests/test_wpu_a2pico2_slot1_fw_armed.c` (exec variant)
- `firmware/wpu-rp2350/Makefile`, `firmware/wpu-rp2350/pico/CMakeLists.txt`
- `emulator/mame/slot1rom-model.lua`
- `scripts/test-a2-3798-slot1rom-mame.sh`
