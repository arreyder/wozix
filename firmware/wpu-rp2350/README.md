# wpu-rp2350 — WPU reference firmware/BSP (clean-room scaffold)

Host-testable C11 core for the WPU (Wozix Peripheral Unit) wire/register ABI
v0.1 and the two RP2350 board targets:

| target | slot | posture |
|---|---|---|
| A2Pico2 reference peripheral | 5 | reversible UF2 overlay (SmartPort card today) |
| CoGS carrier | 6 | owner-gated; the resident CoGS firmware is never overwritten implicitly |

See `docs/hardware/wpu/rp2350-bsp-architecture.md` for the slot-bus
contract, the wire/register ABI, and what remains bench work.

## Build and test (host, no SDK needed)

```
make            # build/libwpu.a
make test       # plain + ASan/UBSan runs (sanitizers skipped if unsupported)
make pico       # cross-build hook: prints a skip when PICO_SDK_PATH is unset
```

`make test` is deterministic: every run reports
`test_wpu: 2139 checks, 0 failures`, with 0 warnings under
`-std=c11 -Wall -Wextra -Werror -pedantic`.

## Layout

| path | what |
|---|---|
| `include/wpu_abi.h` | wire/register constants, frame types, statuses, capability bits, wire helpers |
| `include/wpu_bsp.h` | board descriptors, pin map, SPSC ring, protocol state machine |
| `src/wpu_crc.c` | CRC-16/CCITT-FALSE (incremental + one-shot) |
| `src/wpu_ring.c` | bounded lock-free SPSC byte ring (C11 atomics) |
| `src/wpu_proto.c` | PING/CAPS/ECHO/RESET machine with fault + overflow recovery |
| `src/wpu_board_a2pico2.c` | A2Pico2 descriptor, board lookup, CAPS encoder |
| `src/wpu_board_cogs.c` | CoGS carrier descriptor, descriptor validation |
| `test/test_wpu.c` | deterministic unit/property tests, seeded corruption fuzz |
| `pico/CMakeLists.txt` | Pico SDK (RP2350) cross-build hook — first build is a bench step |

## Guard rails

- **No dynamic allocation** anywhere in the core; ring storage is static.
- **No hard reset or flash op on the wire**: `RESET` is a soft protocol
  reset. Firmware recovery is BOOTSEL + UF2, owner-driven.
- **Unprobed pin maps**: both board descriptors ship with
  `WPU_PINMAP_FLAG_UNPROBED`; do not build a bus decoder before the map is
  read out on the bench.
- 0 production guest/kernel bytes: this directory links into nothing the
  Apple II boots today.
