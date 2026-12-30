# Open CoGS firmware (clean-room, Phase 1 Slice 1A)

Clean-room RP2350A (Pico 2 W) firmware foundation for an open-source
A2CoGS replacement, derived only from the published CoGS Technical
Reference Rev 52 as consolidated in
`docs/research/open-cogs-phase0-audit.md`. No proprietary firmware
code was consulted or copied. The socketed factory fw 1.51 Pico module
and card are never touched by this work.

Slice 1A contents:

- `include/cogs_pinmap.h` - 30-GPIO pin map with compile-time
  zero-overlap assertions (the legal A0-A7 == D0-D7 shared-bus alias
  excepted). Transceiver OE/DIR polarities stay
  `COGS_PIN_FLAG_UNPROBED` until an unpowered DMM continuity record
  exists; no pin may be driven on hardware before that record.
- `include/cogs_proto.h`, `src/cogs_proto.c` - `$C0n0-$C0nF` register
  profile (Open `VERSION=$86`, `ID=$A2`), 4 KiB / 16 KiB static SPSC
  rings, bounded `[op][len][payload]` frame parser (payload
  <= 2048 B), cancel/reset generations, CONTROL pulses. No malloc.
- `pio/cogs_bus.pio` - three clean-room PIO programs (address
  capture, read drive, write sample) keeping ADDR_OE and DATA_OE
  mutually exclusive inside the ~489 ns bus phase (~73 cycles at
  150 MHz). Delay counts are placeholders pending Phase 5 scope
  verification against the ~500 ns read deadline.
- `src/cogs_bus_model.c` - deterministic host model of the same
  cycle-phase discipline, used by the tests.
- `test/test_open_cogs_proto.c`, `Makefile` - host unit tests.

Run: `make -C firmware/open-cogs -j4 test` (host GCC with
`-Wall -Wextra -Werror`; also assembles the PIO file when `pioasm`
is present and cross-compiles the core when `arm-none-eabi-gcc` is
present).

Out of scope for 1A: W5500/network dispatch, slot ROM and `$C800`
overlays, the proposed guest capability-query opcode (needs an owner
protocol amendment), and all hardware/flashing (Phase 5 gate).

## Phase 1C (A2-4087): RP2350 BSP

- `bsp/rp2350/` - Pico SDK image (`make -C firmware/open-cogs rp2350`,
  auto-detects `tools/pico-sdk-2.1.1`; prints `COGS-PICO-SKIP` without an
  SDK). SPI0 @ 24 MHz W5500 transport, PIO0 bus programs with
  `jmp_pin=GPIO2` late-token guards, Core 0 bus loop / Core 1 service loop.
- Bus state machines and OE/DIR pins stay disabled unless built with
  `-DCOGS_CONTINUITY_VERIFIED=1` (requires the DMM continuity record).
- `COGS_BARRIER()` is a real `dmb` on Arm; `COGS_PIO_LATE_TOKEN`
  sentinels are counted and discarded; guest wire capability query
  `COGS_OP_CAPS` ($7F) and stable `COGS_WIRE_ERR_*` codes (GH #86).
