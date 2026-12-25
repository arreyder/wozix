# wpu-rp2350 — WPU reference firmware/BSP (clean-room scaffold)

Host-testable C11 core for the WPU (Wozix Peripheral Unit) wire/register ABI
v0.1 and the two RP2350 board targets:

| target | slot | posture |
|---|---|---|
| A2Pico2 reference peripheral | 5 | reversible UF2 overlay (SmartPort card today) |
| CoGS carrier | 6 | owner-gated; the resident CoGS firmware is never overwritten implicitly |
| CoGS open (A2-1900) | 6 | clean-slate spare Pico 2 WH; placeholder pin map + bus-safe startup; W5500 seam linked but disabled |

See `docs/hardware/wpu/rp2350-bsp-architecture.md` for the slot-bus
contract, the wire/register ABI, and what remains bench work.

## Build and test (host, no SDK needed)

```
make            # build/libwpu.a
make test       # plain + ASan/UBSan runs (sanitizers skipped if unsupported)
make crosscheck # Cortex-M33 cross-compile of every hardware-independent source
make pico       # cross-build hook (pico2: standalone + cogs-open): prints WPU-PICO-SKIP "not qualified" when PICO_SDK_PATH is unset
make pico-slot1 # opt-in standard-A2Pico2 Slot-1 image (own build tree, never flashed here)
make pico-check # same but fails when the SDK is missing (bench/qualification runs)
scripts/check-cogs-open-bsp.sh  # A2-1900 target gate: guard, host x2, cross, stack, .uf2
```

`make test` is deterministic: every run reports `test_wpu: 2151 checks,
0 failures` (plus the loopback/CDC/trace/GPIO-safe/W5500 suites), with 0
warnings under `-std=c11 -Wall -Wextra -Werror -pedantic`; `make test-asan`
is the alias for the same suite under ASan/UBSan.  The A2-1900 suites are
`test_wpu_gpio_safe` (40 checks), `test_w5500_spi` (51) and
`test_w5500_independence` (100, canonical digest `67c2c9b5`).

### RP2350 cross-compilation (A2-1865)

`make crosscheck` (or `scripts/check-wpu-cross.sh`, which also asserts the
`WPU-PICO-SKIP` contract) compiles the core, the MMIO window + firmware glue,
the trace service and the `wpu-runtime` verifier/VM/bridge with
`arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -Os` under the host-strict warning
set, partial-links them with `-nostdlib -r`, and reports the exact footprint.
Measured on GCC 14.2.1 (2026-12-19, A2-1912 consolidated head): **17
objects, 0 warnings, `.text=13,192 .rodata=948 .data=0 .bss=36,896` (sum
51,036 B)** for the RP2350 image minus the SDK/startup (A2-1900 reported
13,188/51,032; the +4 B is the merged board dispatch). `make pico` with
`WPU_GH20_PREDICT=ON` additionally links the GH20 predictor into the
reference image; `scripts/check-wpu-cross.sh` builds and stack-gates OFF,
ON and the cogs-open target. `make pico` still prints
`WPU-PICO-SKIP: full .uf2 link not qualified` and stays green without the SDK;
`make pico-check` fails loudly for qualification runs.

Pinned standalone Pico 2 WH recipe (first build is an owner-present bench
bring-up step; nothing here is flashed by automation):

```sh
# 1. pinned SDK (2.1.1, RP2350/Pico 2 support; clone with submodules)
git clone --branch 2.1.1 --recurse-submodules \
    https://github.com/raspberrypi/pico-sdk.git ~/pico-sdk/2.1.1
git -C ~/pico-sdk/2.1.1 describe --tags        # must print 2.1.1
export PICO_SDK_PATH=~/pico-sdk/2.1.1

# 2. cross-build the firmware (WPU_PICO_USB_STDIO=ON for Pico 2 WH USB CDC)
cmake -S firmware/wpu-rp2350/pico -B build/pico-rp2350 \
      -DPICO_BOARD=pico2 -DWPU_PICO_USB_STDIO=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/pico-rp2350 --parallel
ls -l build/pico-rp2350/wpu-rp2350-firmware.uf2

# 3. flash: BOOTSEL, copy the .uf2 (owner-driven; A2Pico2 slot 5 overlay)
```

Host tools needed: `git`, `python3`, `cmake >= 3.13`, `arm-none-eabi-gcc`
(`gcc-arm-none-eabi`), optionally `ninja`/`picotool` (the SDK builds
`picotool` itself). The firmware links the module runtime
(`wpu-runtime/src/{wpu_verify,wpu_vm,wpu_rp2350_bridge}.c`); the slot bus
decoder remains bench bring-up work, so the image answers nothing on the
slot bus until the GPIO map is probed.

#### Standalone Pico 2 WH USB bring-up (A2-1876) — OWNER-GATED, physical only

`pico/main_cdc.c` (A2-1877: unified A2-1875/A2-1876 entry) pumps the A2-1870 USB CDC framed transport (wpu_proto +
wpu_rp2350_bridge) over USB stdio; `make pico` defaults to
`WPU_PICO_USB_STDIO=ON` (UART stdio is then disabled so the CDC stream stays
binary-clean). Verified HOST/CROSS-BUILD only (SDK 2.1.1 @ `bddd20f9`,
reproducible `.uf2`); automation never flashes hardware.

```sh
PICO_SDK_PATH=~/wozix/tools/pico-sdk-2.1.1 make -C firmware/wpu-rp2350 pico
# hold BOOTSEL while plugging the Pico 2 WH into USB; it mounts as RP2350
cp firmware/wpu-rp2350/build/pico/wpu-rp2350-firmware.uf2 /media/$USER/RP2350/  # reboots; CDC appears as /dev/ttyACM*
```

## Slot-1 armed WPU offload bench (A2-3672)

`make slot1-bench` assembles the standalone bare-metal 65C02 tool
`build/wpu_slot1_bench.bin` (load address `$0800`, 6,681 B, code ends at
`$2218`, zero Wozix kernel/Bank-59 bytes).  It auto-probes the armed A2Pico2
Slot-1 window `$C090-$C093` for `57 50 01 0F`, writes `CTRL.RESET` before each
feed (and after timeout, `STATUS.ERR`, or a bad `OUT_LEN`) to drop stale staged
bytes/BUSY/DONE state, streams `64/256/1024/4096 B` payloads through the
unrolled `LDA (ptr),Y / STA $C096 / INY` page feed, polls `$C094` for
`DONE|ERR` with a 256-read bound, requires `OUT_LEN` to equal exactly 4 (CRC-32)
or 32 (SHA-256) bytes, drains them from `$C096`, and compares bit-exact results
against stock table-driven 65C02 software.  Before each mode-1 run the report
poisons `OUT` with the complement of the saved software digest, and `ok` is
forced to 0 on `FLAGS` bit 2 or nonzero `ERRCODE`, so a timeout/ERR/short or
empty drain can never leave the software digest matching itself.  Live state
avoids A2BENCH CSW (`$36/$37`) and the monitor `$20-$2F` window; flags, scratch,
and CRC state sit in `$70-$7C` inside the `$60-$9F` window that A2BENCH
`run_guarded` saves/restores.  If the card is absent (or any identity byte
mismatches), the same binary cleanly falls back to software.

`tests/test_wpu_slot1_bench.py` (run by `make test-plain` and, under
ASan/UBSan, `make test-sanitize`) links the real portable
`wpu_a2pico2_slot1_fast.c` state machine to `vrEmu6502` via
`tests/wpu_slot1_sim.c`.  The simulator holds the device BUSY for a guest-cycle
latency anchored to the physical `a2e0` @ `cac87724` bring-up (27 cycles per
poll loop; CRC-32 worst 27 polls = 729 cycles; SHA-256 21 polls at 1 KiB = 567
cycles, 72 polls at 4 KiB = 1,944 cycles, conservative 567 below 1 KiB and
linear in between).  It cross-checks all eight absent-card fallback runs against
`tools/a2emu65.c` for bit-exact results and identical cycle counts, and runs
negative controls: `ERR`, stuck `BUSY`, zero/short/high `OUT_LEN` fault
injection (both operations must print `ok=0` and `pass=0`, with poisoned `OUT`
untouched), pre-staged junk FIFO/OP/LEN+DONE state (must reset and remain
bit-exact), and `COUT` monitor-zero-page `$24/$25/$28/$29` scrambling.

Host measurements (`total = feed + control + poll + drain`, slots are exact
65C02 guest cycles including the mandatory Slot-1 probe in control):

| op | bytes | feed | control | poll | drain | total WPU | software | net saved |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| CRC-32 | 64 | 731 | 143 | 760 | 124 | 1,758 | 5,396 | 3,638 |
| CRC-32 | 256 | 2,851 | 143 | 760 | 124 | 3,878 | 19,852 | 15,974 |
| CRC-32 | 1,024 | 11,344 | 143 | 760 | 124 | 12,371 | 78,984 | 66,613 |
| CRC-32 | 4,096 | 45,316 | 143 | 760 | 124 | 46,343 | 315,520 | 269,177 |
| SHA-256 | 64 | 731 | 143 | 600 | 654 | 2,128 | 1,067,751 | 1,065,623 |
| SHA-256 | 256 | 2,851 | 143 | 600 | 654 | 4,248 | 2,665,941 | 2,661,693 |
| SHA-256 | 1,024 | 11,344 | 143 | 600 | 654 | 12,741 | 9,061,785 | 9,049,044 |
| SHA-256 | 4,096 | 45,316 | 143 | 1,976 | 654 | 48,089 | 34,641,237 | 34,593,148 |

The stock 65C02 SHA-256 software column is an intentionally simple
table-driven reference baseline (generic 32-bit helpers and per-bit rotates,
~8,450 cycles/byte at 4 KiB), not the best possible stock 65C02 SHA-256
implementation; SHA-256 net-savings numbers are relative to this unoptimized
reference baseline.

Exact integer break-even payload sizes: **CRC-32 15 B** (at 14 B software still
wins by 25 cycles; at 15 B WPU wins by 38) and **SHA-256 0 B** (the offload
already wins on the empty message's single pad block).  The full A2BENCH report
is 413 bytes, inside the 512-byte COUT window, and reports `pass=1` both with
the card present (`src=W`) and absent (`src=S`).

Physical run on `a2e0` (card present; expected ~48M cycles ~48 s, hence an
explicit timeout; do not flash anything):

```sh
make -C firmware/wpu-rp2350 slot1-bench
python3 tools/a2benchctl.py run firmware/wpu-rp2350/build/wpu_slot1_bench.bin \
    --addr 0x0800 --timeout 120 --retries 1
```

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
| `src/wpu_board_cogs_open.c` | A2-1900 clean-slate open CoGS descriptor + placeholder pin map + continuity compile-time guard |
| `include/wpu_gpio_safe.h`, `src/wpu_gpio_safe.c` | reset-to-bus-safe GPIO sequence (high-Z before bus lock; never drives) |
| `include/w5500_spi_iface.h`, `src/w5500_spi.c` | hardware-independent W5500 SPI seam (own archive `build/libwpu-net.a`) |
| `test/test_wpu.c` | deterministic unit/property tests, seeded corruption fuzz |
| `tests/test_wpu_gpio_safe.c` | pin-state fake: zero premature bus drive, abort/failure paths |
| `tests/test_w5500_spi.c`, `tests/w5500_spi_mock.h` | W5500 frame/probe/mock tests |
| `tests/test_w5500_independence.c` | compute digest identical with networking disabled/enabled/faulted/absent |
| `pico/CMakeLists.txt`, `pico/main_cogs_open.c` | Pico SDK (RP2350) cross-build hook for both firmware targets — first build is a bench step |

## Guard rails

- **No dynamic allocation** anywhere in the core; ring storage is static.
- **No hard reset or flash op on the wire**: `RESET` is a soft protocol
  reset. Firmware recovery is BOOTSEL + UF2, owner-driven.
- **Unprobed pin maps**: the A2Pico2/CoGS descriptors ship with
  `WPU_PINMAP_FLAG_UNPROBED`; do not build a bus decoder before the map is
  read out on the bench.  The cogs-open descriptor additionally requires the
  compiled-in continuity marker (`WPU_PINMAP_FLAG_CONTINUITY_VERIFIED`) and
  a `NEEDS-PHYSICAL-CONTINUITY-CHECK` compile-time guard: defining
  `WPU_COGS_OPEN_CONTINUITY_RECORD` while the placeholder map is in place
  fails the build (A2-1900).
- 0 production guest/kernel bytes: this directory links into nothing the
  Apple II boots today.

## Module-authoring pattern: length-free reductions (A2-1572/1573)

The bridge zeroes linear memory up to the module's `mem_ceiling` and then
copies the EXEC input at offset 0. A reduction over the *whole ceiling*
(e.g. `REDUCE_SUM` or `XOR_FOLD` host calls with `len = mem_ceiling`)
therefore needs no baked input length and no loop: trailing zero bytes
are the identity element for both sum and xor. `wpuctl`'s built-in
`sum`/`xor` reference modules (`apps/maux/wpuctl_core.h`) are exactly
`PUSH 0; PUSH 256; CALL_HOST <reduce>; RET` with a 256-byte ceiling, so
any `exec` input up to the frame bound reduces correctly. Prefer this
shape for whole-buffer reductions over hand-written bytecode loops.
