# Standard A2Pico2 Slot-1 pinmap & PIO target (A2-3598)

**Status:** HOST-qualified portable logic + pinned-SDK UF2 build
evidence below. **Nothing flashed.** This is the follow-on to the
A2-3595 pre-flash packet (PR #85, not yet in this base): it wires the
upstream-verified standard-A2Pico2 pinout into a dedicated Slot-1 WPU
target that is non-booting by construction.

**Track:** `P1-HW-4B-A2PICO2-SLOT1-PINMAP-PIO` (gh#16).
**Upstream:** `oliverschmidt/a2pico` @
`3dde515a6b8d49f6dbe7855406b2f3e635e40a98` (MIT, Oliver Schmidt).
Attribution is preserved in `include/wpu_a2pico2_slot1.h`,
`pico/a2pico2_slot1.pio`, and `pico/main_a2pico2_slot1.c`.

## 1. Verified standard-A2Pico2 hardware reference

Inspected directly from upstream at the pinned commit
(`a2pico.h`, `a2pico2.c`, `a2pico2.pio`, `boards/a2pico2.h`):

| item | upstream fact | where |
|---|---|---|
| Chip/package | RP2350B QFN-80, `PICO_RP2350A=0` | `boards/a2pico2.h` |
| Flash | 2 MiB W25Q080, boot stage2 `W25Q080`, clksdiv 2 | `boards/a2pico2.h` |
| IRQ | GPIO0 (RP2350), active-low by direction toggle | `a2pico.h` |
| PHI0 | GPIO1 | `a2pico2.pio` |
| Address | A0..A11 on GPIO2..13 (12 pins) | `a2pico2.pio` |
| Data | D0..D7 on GPIO14..21 | `a2pico2.pio` |
| R/W | GPIO22 | `a2pico2.pio` |
| ENBL (standard only) | GPIO26, the board-level common select | `a2pico2.pio`, `a2pico2.c` |
| RESET (standard only) | GPIO27, both-edge IRQ | `a2pico2.c` `a2_reset()` |
| Lite selects | DEVSEL/IOSEL/IOSTRB on GPIO26/27/28 via PIO1 programs | `a2pico2.pio`, `a2pico2.c` |
| Lite detection | `sysinfo_hw->package_sel & 1` (QFN-60) | `a2pico2.c` `a2pico_init()` |
| System clock | 200 MHz (`set_sys_clock_khz(200000)`) | `a2pico2.c` |

How the standard board decodes selects (the design point of this
target): upstream standard firmware has **no** separate DEVSEL/IOSEL/
IOSTROBE GPIOs. The board asserts the single ENBL pin for a selected
cycle of **any** window, the PIO0 `addr` program latches
A0..A11+D0..D7+R/W (21 bits, GPIO2..22 contiguous) on the ENBL falling
edge, and the `read` program drives D0..D7 until ENBL rises. Window
identity therefore exists only in the latched address — which is
exactly why the Slot-1 wrapper qualifies the address in C before
queueing any reply (section 2). The Lite board instead decodes the
three selects on PIO1 and has no RESET pin; this target rejects that
variant (next section) rather than guessing at shared pins.

Reset semantics (upstream `a2_reset()`): on GPIO_RESET falling edge,
disable all bus state machines and force D0..D7 pindirs to inputs
*immediately* ("get off the bus no matter what"); on the rising edge,
re-initialise and re-enable the state machines. Our portable model
(`wpu_a2pico2_bus_reset_fall/rise`) mirrors that order and is
HOST-tested; the Pico entry installs the same both-edge IRQ.

## 2. Slot-1 WPU target (`firmware/wpu-rp2350`)

- Header `include/wpu_a2pico2_slot1.h`: MIT attribution, GPIO
  constants, pinout descriptor, window enum, variant gate, reset
  model.
- Portable logic `src/wpu_a2pico2_slot1.c`: pinout record, Slot-1
  board descriptor (`WPU_BOARD_A2PICO2_SLOT1`, slot byte 1, caps
  without `SLOT_ROM_SHADOW`/`SMARTPORT` — non-booting by descriptor),
  window qualification, drive permission, reset model, Lite gate.
  The BSP pin map records the upstream numbers (selects shared on
  ENBL=26) but stays `UNPROBED`: metered continuity on the physical
  spare is still required before the shared bus-safe startup arms.
- PIO wrapper `pico/a2pico2_slot1.pio` + `pico/main_a2pico2_slot1.c`:
  MIT-derived `addr`/`read` programs on PIO0; Core 1 latches each
  ENBL cycle, qualifies it, and queues a reply **only** for Slot 1
  DEVSEL reads (`$C090-$C09F`, R/W=read), serving the portable
  `wpu_mmio` register model. Core 0 is USB CDC stdio telemetry.
  GPIO_RESET fall releases the bus unconditionally; boot starts
  bus-input-only (D0..D7 pindirs are inputs until a DEVSEL read
  drives them). Lite/RP2350A variants halt before arming anything.
- The shipped Slot 5 descriptor and the standalone `pico2` target are
  untouched; `wpu_board_find()` gains the Slot-1 id additively.

Window qualification (from latched A0..A11 + ENBL):

| decoded window | address (low 12 bits) | drives D0..D7? |
|---|---|---|
| Slot 1 DEVSEL `$C090-$C09F` | `0x090-0x09F` | **only on reads** |
| Slot 1 IOSEL page `$C100-$C1FF` | `0x100-0x1FF` | never |
| Expansion ROM `$C800-$CFFF` | `0x800-0xFFF` | never |
| ENBL inactive / other slots / softswitch | — | never |

So the Slot-1 image cannot drive `$Cn00-$CnFF` or `$C800-$CFFF`,
cannot shadow a boot ROM, and cannot hijack the Slot 5 SmartPort boot
path — the A2-3595 Slot-1-only rule is enforced in the qualifier, not
just documented.

## 3. HOST verification

`make -C firmware/wpu-rp2350 test` (plain + ASan/UBSan) includes the
new `test_wpu_a2pico2_slot1` suite: pinout constants and BSP mapping,
descriptor/CAPS facts (slot byte 1, no ROM shadow/SmartPort, no
`PINMAP_PROBED` claim while UNPROBED), exhaustive window table
(DEVSEL offsets, full IOSEL page, ROM window samples, ENBL-inactive
sweep), reset fall/rise release order, Lite/RP2350A rejection, and
the bus-safe silent path for the UNPROBED descriptor. Results at the
submission head are recorded in the A2-3598 report (counts + rc).

`make -C firmware/wpu-rp2350 crosscheck`: Cortex-M33 `-Os` compile of
the portable sources including the new Slot-1 logic.

## 4. UF2 build evidence (pinned Pico SDK 2.1.1)

Built with `make -C firmware/wpu-rp2350 pico` against the pinned Pico
SDK 2.1.1 (`PICO_BOARD=pico2`, the RP2350B board config) at the
qualification head. (A2-3601 rework note: the Slot-1 board descriptor
later moved into `wpu_board_a2pico2.c` to fix explicit-source-list
links, which changes the linked image; the hashes below predate that
move and must be regenerated by a fresh rebuild — the section-5
checklist already gates any flash on exactly that.) One environmental caveat, recorded rather than
hidden: the stock 2.1.1 `pioasm` host tool does not compile under this
host's g++ 15 (its own headers miss `<cstdint>`), so the build used a
throwaway copy of the SDK with that two-line include added under
`/tmp` (patched `pio_types.h`/`output_format.h` only; SDK sources and
the pinned commit otherwise untouched, no repo file changed for
this). The kernel/firmware `.pio` assembly and all target code are
the repo files named above.

| artifact | SHA-256 | size | text/data/bss (ELF) |
|---|---|---|---|
| `wpu-rp2350-a2pico2-slot1.uf2` | `acc458c2ccfc31ef53eeddbdeb6fcea6cb5b562786fdfdd4c9918a87b4e7f686` | 69632 B | 34432 / 0 / 7996 B |
| `wpu-rp2350-firmware.uf2` (unchanged target in this build) | `b7dd941112d1c0e0c1a7a15bb69883cb0b7392d31f0f981e2ccacc4a5d2ec93e` | 64512 B | 31828 / 0 / 126576 B |
| `wpu-rp2350-cogs-open-firmware.uf2` (unchanged target) | `4c9e0621fc2dc8e642f87e337cde461804195dca9c78c4844bb86c3d6c003dc8` | 68608 B | 34020 / 0 / 126608 B |

Flash footprint of the Slot-1 image is its 34432 B text (data 0; UF2
container 69632 B with 256 B blocks). SRAM static use is 7996 B bss;
core-0 stack remains `PICO_STACK_SIZE=0x1000` in SCRATCH_Y
(`__StackTop` 0x20082000, `__StackBottom` 0x20081000 in the ELF map).
Crosscheck (SDK-free partial link): text 13406 B, rodata 1118 B,
data 0 B, bss 36896 B over 18 objects, 0 warnings. Rebuild from a
clean `build/pico` with the pinned SDK and compare the SHA-256 values
above before any future flash approval. **No flashing was performed.**

## 5. Updated pre-flash checklist (supersedes the A2-3595 deltas)

- [ ] PR #85 packet reviewed; this target reviewed as its follow-on.
- [ ] PIO FIFO word layout (bit extraction in `main_a2pico2_slot1.c`)
      bench-verified on a logic analyser before first Slot-1 power-on.
- [ ] Metered continuity record for the spare compiled in
      (`CONTINUITY_VERIFIED`) or the flashed image kept bus-silent by
      the UNPROBED gate, explicitly recorded either way.
- [ ] Stock `A2retroNET` UF2 for this standard variant in hand with
      SHA-256 recorded; BOOTSEL restore drilled (per A2-3595 s5).
- [ ] UF2 hash below matches a fresh pinned-SDK rebuild from HEAD.
- [ ] Seating into powered-off a2e0 **Slot 1 only**, owner present;
      Slot 5 card untouched; power-off abort watched.
- [ ] **Explicit owner flashing approval recorded** (serial
      `REDACTED_DEVICE_ID`, artifact SHA-256). Until then: **do not flash**.

## 6. Limitations

Trusted: upstream commented/published map matches this spare's PCB
revision (to be closed by the continuity record); PIO latch timing
matches upstream's proven programs on this board (the FIFO layout
extraction is bench work). Out of scope: real-bus timing closure,
guest coexistence load tests, and any flashing.
