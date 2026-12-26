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
- The shipped Slot 5 descriptor is unchanged, and the standalone
  `pico2` and cogs-open images still build for `PICO_BOARD=pico2`
  (`make pico`, `build/pico`). The Slot-1 image is opt-in
  (`make pico-slot1`, `build/pico-slot1`, `PICO_BOARD=a2pico2`);
  `PICO_BOARD` is global to a CMake tree, so the two never share one.
  `wpu_board_find()` gains the Slot-1 id additively.

Behaviour once a continuity record opens the gate (A2-3607):

- D0..D7 are handed back to PIO0 (pindirs inputs) after the bus-safe
  pass leaves them on SIO.
- Only the RESET IRQ releases and re-arms. It follows the pin level,
  so a fall and rise delivered together still re-arm. Arming happens
  with interrupts masked until the lock is recorded.
- A cycle cut off by RESET is dropped: no reply is queued, no write is
  applied, and the stale PIO write-sample IRQ is cleared.
- The board validator lets DEVSEL/IOSEL/IOSTROBE share one GPIO for
  this board id only; every other duplicate is still rejected.

Window qualification (from latched A0..A11 + ENBL):

| decoded window | address (low 12 bits) | drives D0..D7? |
|---|---|---|
| Slot 1 DEVSEL `$C090-$C09F` | `0x090-0x09F` | **only on reads** |
| Slot 1 IOSEL page `$C100-$C1FF` | `0x100-0x1FF` | never in default/armed builds; opt-in `WPU_A2PICO2_SLOT1_EXEC_ROM=1` only at `$C180-$C186` reads (gh#50, see `a2pico2-slot1-executable-rom.md`) |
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

`test_wpu_a2pico2_slot1_fw` compiles the real Core 1 wrapper against
a fake SDK (`tests/fake-pico`) with a test-only continuity-verified
descriptor. It checks data-pin muxing and RESET edges during idle,
boot, a read and a write. `test_wpu_a2pico2_slot1_fw_armed` compiles
the same wrapper with `WPU_A2PICO2_SLOT1_ARMED=1` and exercises the
armed descriptor lock, full START/BUSY/STATUS/drain transaction with
the Core 0 worker stepped separately, DEVSEL reads served while BUSY,
reset during BUSY, abort between the last input byte and publication,
and CTRL RESET preserving the staged input bank. Neither models PIO
timing or electrical behaviour.

`make -C firmware/wpu-rp2350 crosscheck`: Cortex-M33 `-Os` compile of
the portable sources including the new Slot-1 logic.

## 4. UF2 build evidence (pinned Pico SDK 2.1.1)

`make -C firmware/wpu-rp2350 pico` (`PICO_BOARD=pico2`) and
`make -C firmware/wpu-rp2350 pico-slot1` (`PICO_BOARD=a2pico2`, the
vendored RP2350B header in `pico/boards/a2pico2.h`), at the A2-3607
rework. The stock 2.1.1 `pioasm` host tool does not compile under g++
15 (missing `<cstdint>`); both builds ran with
`CXXFLAGS='-include cstdint'`, with no SDK or repo file changed.

| artifact | SHA-256 | size | text/data/bss (ELF) |
|---|---|---|---|
| `pico-slot1/wpu-rp2350-a2pico2-slot1.uf2` | `70a9977a3c98b5debf8813175bbc3345762c3363469f757485ac5585d14fd11a` | 75776 B | 37592 / 0 / 8064 B |
| `pico/wpu-rp2350-firmware.uf2` | `9ef918d5fac9c6d1980cf993939917d69f6a4f76234379d6fd9de2ef3df49ca7` | 64512 B | 31860 / 0 / 126576 B |
| `pico/wpu-rp2350-cogs-open-firmware.uf2` | `a64d7549bd205cd35de982f3818a36e6be98719454dc66ed33d9643c0d9c1df7` | 68608 B | 33940 / 0 / 126608 B |

The SDK embeds the build date (and source paths can leak into images),
so a rebuild on another day or checkout may not reproduce these
hashes. Record the hash of the exact file to be flashed.

Flash footprint of the Slot-1 image is its 37592 B text (data 0; UF2
container 75776 B with 256 B blocks). SRAM static use is 8064 B bss;
core-0 stack remains `PICO_STACK_SIZE=0x1000` in SCRATCH_Y
(`__StackTop` 0x20082000, `__StackBottom` 0x20081000 in the ELF map).
Crosscheck (SDK-free partial link): text 14558 B, data 0 B, bss 36896 B over 18 objects, 0 warnings. Rebuild from a
clean build directory with the pinned SDK before any future flash
approval. **No flashing was performed.**

## 5. Updated pre-flash checklist (supersedes the A2-3595 deltas)

- [ ] PR #85 packet reviewed; this target reviewed as its follow-on.
- [ ] PIO FIFO decode (portable `wpu_a2pico2_decode_latched`, HOST-tested
      against upstream `demo/board.c` semantics) and delayed write-SM
      timing bench-verified on a logic analyser before first power-on.
- [ ] Continuity basis reviewed and explicitly recorded: the armed
      descriptor's `CONTINUITY_VERIFIED` is an owner-gated opt-in based
      on the upstream-published pinout plus the spare's factory identity
      (NOT a metered per-net continuity measurement). If a metered record
      is required before flash, capture it now; the default descriptor
      stays `UNPROBED` and bus-silent.
- [ ] Stock `A2retroNET` UF2 for this standard variant in hand with
      SHA-256 recorded; BOOTSEL restore drilled (per A2-3595 s5).
- [ ] SHA-256 of the freshly rebuilt `pico-slot1` UF2 recorded.
- [ ] Seating into powered-off a2e0 **Slot 1 only**, owner present;
      Slot 5 card untouched; power-off abort watched.
- [ ] **Explicit owner flashing approval recorded** (serial
      `REDACTED_DEVICE_ID`, artifact SHA-256). Until then: **do not flash**.

## 6. Limitations

Trusted: upstream commented/published map matches this spare's PCB
revision; the armed descriptor's `CONTINUITY_VERIFIED` flag rests on
that upstream map plus the spare factory identity, not on a metered
per-net continuity measurement (explicit owner sign-off remains the
gate before any flash); PIO latch timing matches upstream's proven
programs on this board (the FIFO layout extraction is bench work). Out
of scope: real-bus timing closure, guest coexistence load tests, and
any flashing.

## Armed fast WPU (A2-3627, opt-in)

`make pico-slot1-armed` / `WPU_A2PICO2_SLOT1_ARMED=1` produces
`wpu-rp2350-a2pico2-slot1-armed.uf2`: the armed descriptor (spare
standard A2Pico2 chipid `REDACTED_DEVICE_ID`, RP2350B QFN-80, 2 MiB
W25Q080, MIT `oliverschmidt/a2pico @ 3dde515a` pinout GPIO_IRQ=0,
PHI0=1, ADDR=2..13, DATA=14..21, RW=22, ENBL=26, RESET=27) plus the
PR #84 register-mailbox + burst-FIFO plane split across the two cores:
Core 1 is dedicated to DEVSEL bus service/publication and Core 0 runs
the CRC32/SHA-256 worker plus stdio telemetry (A2-3630).

**Continuity basis (plain statement):** the armed descriptor's
`CONTINUITY_VERIFIED` flag rests on the upstream-published pinout plus
the spare's live factory identity above, **not** on a metered per-net
continuity measurement. The default `wpu_board_a2pico2_slot1()` stays
`UNPROBED` and bus-silent. The armed image is never flashed by
automation; explicit owner flashing sign-off (target serial + artifact
SHA-256) is required first.

Safety invariants are unchanged: compile-time `#error` when
`PICO_RP2350A != 0`, runtime halt on Lite (`package_sel & 1`) before any
bus pin, never drives IOSEL `$C100-$C1FF` or IOSTROBE `$C800-$CFFF`,
never sets ROM_SHADOW/SMARTPORT (non-booting), D0..D7 only on active
Slot-1 DEVSEL reads while ENBL is low and the epoch matches. Core 0
heartbeat (while idle): `slot1-wpu alive, armed=1 sm_enabled=%u
locked=%u devsel_rd=%lu devsel_wr=%lu resets=%lu`.

### $C090-$C09F register map (armed fast profile)

| off | name | access | meaning |
|---|---|---|---|
| $0 | ID0 | ro | `'W'` (0x57) |
| $1 | ID1 | ro | `'P'` (0x50) |
| $2 | SLOT | ro | 1 |
| $3 | CAPS | ro | bit0 mailbox, bit1 burst FIFO, bit2 CRC32, bit3 SHA256 |
| $4 | STATUS | ro | bit7 DONE, bit6 BUSY, bit5 ERR, bits4..0 error code |
| $5 | CTRL | wo/ro-last | bit7 START, bit1 CLEAR, bit0 RESET |
| $6 | FIFO | rw | write = append input byte; read = pop output byte (0 if none) |
| $7 | OP | rw | 1=CRC32, 2=SHA256 |
| $8/$9 | IN_LEN | rw | u16 LE staged input length |
| $A-$D | RESULT | ro | u32 LE scalar (CRC32 value; SHA256 digest first 4 B) |
| $E/$F | OUT_LEN | ro | u16 LE output bytes (CRC32=4, SHA256=32) |

Guest order: write payload bytes to `$C096`, set `$C097`=OP and
`$C098/$C099`=IN_LEN, write `$C095`=$80 (START), poll `$C094` for
DONE|ERR (check ERR before draining), then read `$C096` OUT_LEN times.
The FIFO is a streaming port (the
256-byte page of the Go prototype would be IOSEL, which this
non-booting target must never drive); payloads are staged up to
4096 B. Discovery is read-only: writes to $0-$4/$A-$F are ignored.

### Probe snippet

Apple II Monitor (reads only):

```
090G   MONITOR:  C090.0094        -> 57 50 01 0F <status>
```

Wozix/guest C-like sequence (addresses absolute):

```c
if (*(volatile uint8_t *)0xC090 != 'W' ||
    *(volatile uint8_t *)0xC091 != 'P' ||
    *(volatile uint8_t *)0xC092 != 1) { /* not armed fast WPU */ }
*(volatile uint8_t *)0xC095 = 0x02;              /* CLEAR */
for (i = 0; i < len; i++)
    *(volatile uint8_t *)0xC096 = payload[i];    /* FIFO in */
*(volatile uint8_t *)0xC097 = 2;                 /* OP=SHA256 */
*(volatile uint8_t *)0xC098 = len & 0xFF;
*(volatile uint8_t *)0xC099 = len >> 8;
*(volatile uint8_t *)0xC095 = 0x80;              /* START */
{
    uint8_t status;
    uint16_t retries = 0;
    do {
        status = *(volatile uint8_t *)0xC094;    /* poll DONE|ERR */
        if (++retries == 0) break;               /* bounded timeout */
    } while ((status & 0xA0) == 0);
    if ((status & 0x20) != 0) {                  /* ERR: code low 5 bits */
        /* report error; do NOT drain the FIFO */
    } else if ((status & 0x80) != 0) {
        for (i = 0; i < 32; i++)
            digest[i] = *(volatile uint8_t *)0xC096;
    }
}
```

Async split-core note (A2-3630 BUS-01/IRQ-01, supersedes A2-3628
Core-1 slicing): `CTRL.START` in the armed image only validates, sets
`STATUS.BUSY` (DONE/ERR cleared), bumps a generation number and hands
the staged input bank to Core 0. Core 0 hashes CRC32/SHA-256 and parks
a generation-tagged result; Core 1 stays dedicated to DEVSEL bus
service and publishes result/out_len/`DONE` only when the completion
generation still matches the live generation, inside the wrapper's
interrupt-masked poll (a barrier orders result/out_len before `DONE`).
While BUSY, FIFO/OP/IN_LEN writes and CTRL.START/CLEAR are ignored,
FIFO reads return 0, and RESULT/OUT_LEN read 0. An accepted START
consumes the staged input (the next payload stages into the other
bank at offset 0), so CLEAR is not required before restaging: a
second START with nonzero IN_LEN and no restaged bytes fails
ERR_LENGTH instead of re-hashing the previous bank, and FIFO appends
without CLEAR hash exactly the new bytes (A2-3631 FAST-01). CTRL RESET clears only
the scalar control fields (never memsets the 4 KiB input buffer) and
bumps the generation; a GPIO_RESET IRQ only bumps the generation and
sets a volatile abort flag, and Core 1's poll applies the abort in the
publishing context. No digest or `DONE` is ever published for an
aborted job. Guests must poll DONE|ERR, check ERR before draining, and
must not treat a BUSY read as a completed digest.

Bus-service bound evidence (HOST): the Core 1 loop never hashes and
never bulk-clears; each iteration polls at most one DEVSEL cycle, does
O(1) register service, copies at most 32 result bytes on publication,
and caps the delayed-write wait at 1024 polls (the PIO sample takes
~64 cycles). `tests/test_wpu_a2pico2_slot1_fw_armed.c` builds the real
wrapper with `WPU_A2PICO2_SLOT1_ARMED=1` against fake-pico and asserts
every DEVSEL read request (including STATUS/ID while BUSY) is queued
for the read SM within one Core 1 idle poll turn, plus reset during
BUSY, abort between the last input byte and publication, CTRL RESET
without buffer erase, and full START/poll/drain. This is a host-model
bound, not a logic-analyser measurement of the physical bus.


## Opt-in executable slot-ROM experiment (gh#50 / A2-3798)

`make pico-slot1-exec` (`-DWPU_A2PICO2_SLOT1_ARMED=ON
-DWPU_A2PICO2_SLOT1_EXEC_ROM=ON`) adds a separate cold IOSEL path serving
the bounded 7-byte template `$C180-$C186` (`LDA #aa / LDX #xx / LDY #yy /
RTS`) from immutable snapshots pinned through RTS. It is never flashed by
automation, and the default `pico-slot1` / `pico-slot1-armed` images are
unchanged (DEVSEL-only, never drive IOSEL). Host tests plus one bounded
`apple2ee` MAME read-tap model are documented with the cycle comparison
and no-go recommendation in
[`a2pico2-slot1-executable-rom.md`](a2pico2-slot1-executable-rom.md).
