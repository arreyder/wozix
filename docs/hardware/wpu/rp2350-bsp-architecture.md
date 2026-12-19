# WPU RP2350 firmware/BSP architecture (clean-room, v0.1)

**Status:** HOST-tested scaffold (`firmware/wpu-rp2350`, `make test`). 0 guest
bytes, 0 kernel bytes, nothing flashed. This document is the hardware and
wire contract the RP2350 firmware is built against; the parts that can only
be settled on the bench are called out in [Bench bring-up](#bench-bring-up).

**Tracks:** WPU P0 — Open RP2350 Firmware/BSP (GitHub #16). Board targets:

| target | slot | role | recovery |
|---|---|---|---|
| **A2Pico2 reference peripheral** | 5 | reference WPU firmware, reversible overlay | UF2 + BOOTSEL, owner-free reflash |
| **CoGS carrier** | 6 | conservative, production equipment | UF2 + BOOTSEL **+ owner-only**; resident CoGS firmware never overwritten implicitly |

Current in-repo facts this builds on (no vendor sources were consulted for
the WPU ABI): the bench A2Pico2 runs A2retroNET-Link and is recognized by
maux as a SmartPort card (`apps/maux/lsslot_core.h`, A2-1373/A2-1477:
CRC-16/CCITT-FALSE `0xB67E` or an `A2Pico`/`A2retro` tag); the bench A2CoGS
at slot 6 runs fw 1.51 and is production equipment
(`docs/hardware/cogs/phase-c-runbook.md`); the A2CoGS/RP2350 offload is
Stage 2 of `docs/architecture/wozix-ssh-bridge.md`.

## 1. Apple IIe slot contract

An RP2350 card sees the //e through its slot connector. The firmware must
honor the bus rules the machine has always had; nothing here stretches a
6502 cycle.

### 1.1 Address spaces

| window | name | select | notes |
|---|---|---|---|
| `$C0n0-$C0nF` (n = slot) | 16-byte I/O window | `DEVSEL` | register file; the only window the WPU register ABI uses |
| `$Cn00-$CnFF` | 256-byte card page | `IOSEL` | card's own page (ROM or I/O); the //e also uses an access here to select the slot's `$C800` ROM |
| `$C800-$CFFF` | 2 KiB expansion ROM | `IOSTROBE` | shared by all slots; only one slot's ROM may drive it at a time; `$CFFF` deselects all slot ROM |

The WPU register file lives in the 16-byte window, so absent-card detection
is a plain read of `$C0n0`: an empty slot floats or mirrors the bus, and a
WPU card answers `'W'`/`'P'`. Cards that shadow `$C800-$CFFF` (the
A2Pico2's SmartPort ROM today) must only drive the bus for their own
selected window and must release it on `$CFFF`.

**Slot I/O base (A2-1824, GH16).** The window is `$C080 + (slot << 4)`:
slot 5 is `$C0D0-$C0DF`, slot 6 `$C0E0-$C0EF`, slot 7 `$C0F0-$C0FF`.
`$C000-$C08F` is the motherboard softswitch / slot-0 region -- `$C000 +
(slot << 4)` would put slot 5 on `$C050` (GRAPHICS) and slot 6 on `$C060`
(TEXT/VIDEO). Guest math lives in `apps/maux/wpuctl_slot.h`.

**Two profiles share the window.** The framed protocol (`wpu_abi.h`: ID0
`'W'`, ID1 `'P'`, ABI `$2`, STATUS `$4`, CTRL `$5`, TX `$6`, ...) and the
fast-MMIO map (`wpu_mmio.h`: ID `$0`, STATUS `$1`, CTRL `$2`, FEED `$3`,
A `$4..$7`, B `$8..$B`, R `$C..$F`) are mutually exclusive per flashed
image and overlap destructively, so a guest must identify the profile with
the read-only probe in `sdk/maux/include/wpu_profile.h` before any write;
the decoder refuses writes outside the bound profile.

### 1.2 Signal set (`WPU_SIG_*` in the BSP)

`PHI0`, `R/W`, `RES`, `IRQ`, `DEVSEL`, `IOSEL`, `IOSTROBE`, `D0-D7`, plus
address lines as needed for the card window decode. The BSP models them as
*logical* signals; the RP2350 GPIO numbers are a per-board pin map
(`wpu_pinmap_t`) that ships **UNPROBED** until the owner reads the
connector out on the bench. Do not build a decoder against unprobed GPIOs.

### 1.3 Bus rules (non-negotiable)

1. **Drive `D0-D7` only while selected.** A card may drive data only for a
   read of its own window (or its selected `$C800` ROM). Any other time the
   pins are inputs.
2. **Respect the single-cycle I/O access.** `$C0nX` reads/writes complete
   in one 6502 cycle; a card never stretches the bus. When the register
   must wait (RX empty, TX full), it answers a status bit and lets an IRQ
   (or host polling) schedule the retry.
3. **Latch writes on PHI0 edges.** RP2350 samples the bus in its own clock
   domain; the PIO oversamples PHI0 and address/data so the register file
   sees stable values. All crossings go through the FIFO/ring path, never
   by reading the pins twice for one event.
4. **IRQ is shared and active-low.** Never drive it high; enable/ack is a
   register operation (`WPU_REG_IRQ`).
5. **Reset releases the bus.** `RES` must place the card in an input-only
   state with the register file at its reset values.
6. **No side effects just from selection.** Reading `$C0n0-$C0nF` must not
   clear state except where the ABI says a read pops (RX), and write-only
   registers ignore reads.

### 1.4 RP2350 implementation shape

- **PIO** decodes `DEVSEL`/`IOSEL`/`IOSTROBE`, `R/W`, and address; the 16
  registers and the byte handshake are PIO/TX-FIFO work at ≥ ~150 cycles
  per 1 MHz bus cycle.
- **DMA** moves bulk payloads between the ring storage and the PIO FIFOs;
  the CPU never bit-bangs the bus.
- **One producer per ring.** The bus side produces into RX (device→host),
  the core consumes; the protocol side produces into TX, the bus side
  consumes. `wpu_ring_t` is SPSC by contract.
- **No dynamic allocation anywhere.** Ring storage is static; the frame
  encoder uses a stack buffer of `WPU_FRAME_MAX` (266) bytes.

## 2. WPU register ABI v0.1

One byte per register in `$C0n0-$C0nF` (`include/wpu_abi.h`):

| offset | r/w | meaning |
|---|---|---|
| `$0`/`$1` | r | `'W'` / `'P'` card ID |
| `$2`/`$3` | r | ABI version, little-endian (`0x0001` = v0.1) |
| `$4` | r | last status (`WPU_ST_*`) |
| `$5` | w | control: bit0 soft reset, bit1 IRQ enable |
| `$6` | w | TX: push one byte host → device |
| `$7` | r | RX: pop one byte device → host |
| `$8` | r | RX count, saturating at 255 |
| `$9` | r | TX free, saturating at 255 |
| `$A` | r/w | IRQ enable / acknowledge |
| `$F` | r/w | scratch byte, zero after reset |

The register file is intentionally boring: framing, retries and recovery
all live in the byte protocol, so a future transport that is not a slot
bus (UART, SPI, an emulator hook) can carry the same frames.

## 3. WPU wire/frame ABI v0.1

```
off size field
0   1    magic0 'W'
1   1    magic1 'P'
2   1    version (1)
3   1    type    (bit7 clear = request, set = response)
4   1    seq     (responses echo the request seq)
5   1    status  (WPU_ST_*; 0 in requests)
6   2    payload_len LE (0..256)
8   n    payload
8+n 2    CRC-16/CCITT-FALSE (init 0xFFFF, poly 0x1021) over bytes 0..7+n
```

| type | dir | payload |
|---|---|---|
| `PING` `0x01` | req | — |
| `CAPS` `0x02` | req | — |
| `ECHO` `0x03` | req | 0..256 bytes, mirrored |
| `RESET` `0x04` | req | — (soft protocol reset) |
| `PONG` `0x81` | rsp | — |
| `CAPS_RSP` `0x82` | rsp | 20-byte capability record |
| `ECHO_RSP` `0x83` | rsp | mirrored payload |
| `ACK` `0x84` | rsp | — (`status = RESET`) |
| `FAULT` `0xF0` | rsp | — (`status` names the failure) |

Request types `0x20..0x26` are the `wpu_mod_v1` offload bridge
(`wpu-runtime/include/wpu_rp2350_bridge.h`); `0x30..0x33` are
`WSP_SVC_TRACE` (`wpu-rp2350/include/wpu_trace_svc.h`). Both attach
through the proto command hook, share the rings, and leave the legacy
commands working.

Status codes: `OK`, `BAD_VERSION`, `BAD_TYPE`, `BAD_LEN`, `BAD_CRC`,
`TX_DROP`, `RESET` (magic resync is silent garbage, not a fault).
Capability record: `u16 board_id`, `u16 abi`, `u32 caps`, `u16 max_frame`,
`u16 tx_ring`, `u16 rx_ring`, `u8 slot`, `u8 flags`, `u32 clock_khz`;
flag bits `REVERSIBLE_BOOT`, `OWNER_GATED`, `PINMAP_PROBED`.

CRC is the same CRC-16/CCITT-FALSE the maux slot recognizer already uses
for card ROM pages, so one implementation covers both.

## 4. Protocol state machine and recovery

`wpu_proto_feed()` is a byte-at-a-time parser with three states (header,
payload, CRC) and one rule: **every malformed frame gets a `FAULT`
response and a resync; the next well-formed frame is answered normally.**
Specifically:

- leading non-`'W'` bytes are silent garbage; a broken `W/?` pair keeps a
  second `'W'` as a possible frame start
- version / length / type are checked at the header, so an oversized
  `payload_len` never consumes payload bytes
- CRC failure is a `FAULT` with the request's seq
- a `RESET` request is answered `ACK` and then clears parser, counters and
  sequence state (soft reset); `wpu_proto_reset()` exposes the same to the
  firmware
- a response that does not fit the TX ring is dropped **whole** and counted
  (`tx_dropped`), never partially written; overflow therefore cannot wedge
  the framing
- all work is bounded: `wpu_proto_pump(rx, tx, budget)` drains at most
  `budget` bytes, so an ISR or main loop can cap its latency

Recovery handshake, v0.1: there is **no** hard-reset or flash command on
the wire. `RESET` and `CTRL.bit0` are soft resets. Restoring firmware is an
owner procedure (BOOTSEL + UF2), and for the CoGS carrier it is explicitly
owner-gated (`WPU_REC_OWNER_ONLY`, `coGS_guard = 1`).

## 5. Board targets

Both descriptors live in `src/wpu_board_a2pico2.c` / `src/wpu_board_cogs.c`
and are validated by `wpu_board_validate()`:

| field | A2Pico2 (slot 5) | CoGS carrier (slot 6) |
|---|---|---|
| id / name | `0x0001` A2Pico2 reference peripheral | `0x0002` CoGS carrier (owner-gated) |
| caps | PING, CAPS, ECHO, RESET_SOFT, IRQ, DMA_BULK, UF2_RECOVERY, SLOT_ROM_SHADOW, SMARTPORT, TRACE | PING, CAPS, ECHO, RESET_SOFT, IRQ, UF2_RECOVERY, **OWNER_GATED_RESET**, TRACE |
| rings | 1024 / 1024 | 512 / 512 |
| recovery | UF2 + BOOTSEL | UF2 + BOOTSEL + **OWNER_ONLY** |
| CoGS guard | 0 | 1 |
| pin map | unprobed | unprobed |

The validator refuses: slot outside 1..7, non-power-of-two or too-small
rings, missing `PING`/`CAPS`, a board with no recovery path, a CoGS guard
without owner-gated reset, an unprobed map with duplicate/out-of-range GPIO
numbers.

## 6. Host verification

`make -C firmware/wpu-rp2350 test` runs the portable core against 2139
deterministic checks (plain and ASan/UBSan builds), covering the board
invariants, ring wrap/full/empty/reset, every protocol command, all fault
classes, truncated and back-to-back frames, TX-ring overflow recovery,
pump budgeting, and a seeded corruption fuzz that must resync and answer
an oracle `PING` every iteration. It also runs the 195-check wpuctl
loopback and the 176-check `$C0nX` profile decoder test (framed vs MMIO
discovery, write gating, pinned constants). The `pico` target prints an
explicit `WPU-PICO-SKIP: ... not qualified` verdict and succeeds when
`PICO_SDK_PATH` is unset, so host CI never needs the SDK; `pico-check`
fails loudly in the same situation for bench/qualification runs. The same
core objects link into the RP2350 firmware (`pico/CMakeLists.txt`).

Two end-to-end loopbacks run on the same core through the real rings and
CRC framing: `tests/test_wpuctl_loopback.c` (the 65C02 `wpuctl` client
against the `wpu_mod_v1` bridge, A2-1567) and
`tests/test_wpu_trace_wsp.c` (`WSP_SVC_TRACE` over real vrEmu6502 bus
cycles, rebuilding and checking the `a2trace_v1` file from drained
chunks, A2-1589). `make -C firmware test` runs everything with one
command.

## Bench bring-up

None of the following is claimed by the host tests; they are the steps that
turn this scaffold into a card, with the owner present:

1. **Probe the pin map.** Read out the slot connector for the A2Pico2
   (slot 5) and the CoGS carrier (slot 6) and fill `wpu_pinmap_t`, clearing
   `WPU_PINMAP_FLAG_UNPROBED`.
2. **Bus decoder.** Write the PIO/DMA decoder against the probed map;
   verify `$C0n0-$C0n3` answers the read-only profile probe (framed:
   `'W'`/`'P'` + ABI 0x0001; MMIO: ID 0x57 + STATUS.READY) and that
   reads of other slots are never disturbed.
3. **Recovery drill.** Before flashing anything, confirm BOOTSEL and the
   UF2 drive, record the factory firmware for the slot, and only then
   flash the WPU test build. For slot 6 the drill is owner-only — the
   resident CoGS firmware is replaced only by explicit owner action.
4. **Absent-card behavior.** With no card (or a card in reset), confirm the
   guest's slot probe sees no `'W'`/`'P'` and that no IRQ is asserted.
5. **EMU/guest path.** Guest-side tooling (a future `wpu` probe/driver) is
   out of scope here: this task changes 0 production guest/kernel bytes.

## Versioning and change rules

- Register offsets, `WPU_ST_*` codes and frame types are append-only; the
  wire `version` byte changes only for an incompatible layout.
- Capability bits are added, never re-numbered; hosts must ignore unknown
  bits and only require `PING`/`CAPS`.
- Any board that can destroy resident firmware must carry an owner-gated
  recovery flag; a descriptor without one fails validation by construction.
