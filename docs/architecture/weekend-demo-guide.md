# Weekend WPU demonstration guide (A2-1905)

One command runs the whole weekend demonstration: the quantified
native/reactive/predictive comparison, the 65C02 measurements on
`a2emu65`, the live module swap through the USB-CDC loopback, and the
firmware-image OFF/ON build with its linked-ELF stack margins.

```sh
# full deterministic self-test (table + canonical JSON; two runs must match)
PICO_SDK_PATH=~/wozix/tools/pico-sdk-2.1.1 \
  scripts/demo-weekend-wpu.sh --check

# fast run without the SDK leg
scripts/demo-weekend-wpu.sh --skip-build

# against the spare Pico 2 WH when the owner plugs it in
scripts/demo-weekend-wpu.sh --device /dev/ttyACM0
```

Exit status is 0 only when every leg passes.  Nothing is flashed; no
MAME boot; no `os/` bytes.  `--json` prints only the canonical report.

## Evidence tags

Every number carries the same strict labels the GH #20 closeout uses:

| tag | meaning |
|---|---|
| **HOST** | executed on this workstation (host-compiled C/Python); no 6502 or RP2350 silicon |
| **MODEL** | measured on the reference model / held-out workload model |
| **EMU(a2emu65)** | executed on the cycle-accurate 65C02 emulator |
| **CROSS-BUILD** | compiled/linked by `arm-none-eabi-gcc` / the Pico SDK; not executed |
| **PHYSICAL** | executed against the real Pico 2 WH over `/dev/ttyACM*` (owner-gated; never used by `--check`) |

## Leg 1 — strategies on the A2-1631 corpus (MODEL)

`scripts/wpu-predictor-masked-replay.py` runs the matched three-strategy
replay: **native** (all-software baseline) vs **reactive** offload vs
**predictor**, plus memoization as the strict cache baseline.  The
held-out section reports the independent `http-get` and `vfs-walk`
families trained on the other split (`net_saved` = guest cycles removed
by speculative execution).  The predictor consumes only physically
observable features (markers, slot submit/readback, watched-window bus
traffic, service history); CPU-only features are refused fail-closed.

## Leg 2 — HOST predictor gates

* the C99 predictor suite (`tools/wpu-predictor`, 20,940 checks),
* the C99↔Python differential parity (`scripts/test-a21869-parity.py`),
* the GH20 firmware-port replay/decode gate
  (`scripts/test-a21879-fw-predictor.sh`, plain + ASan/UBSan ×2), which
  proves the firmware decodes the held-out captures decision-identically
  to the model.

## Leg 3 — a2emu65 65C02 measurements (EMU(a2emu65))

* **module-exec smoke**: `bench/wpu_mod_exec.s` (the real 65C02 client:
  framed EXEC request, `$C080 + (slot<<4)` window writes, bounded TXFREE
  poll, response CRC/type/seq/status verification) runs against a
  canned card seeded with the host oracle's exact response.  The request
  bytes must be byte-exact and the result must be the reference CRC-32
  of `"123456789"` (`0xCBF43926`); four corruption/absence cases must
  fail closed.  Cycles are taken with `--profile` twice and must match.
* **native vs offload A/B**: `bench/wpu_bench.s` measures the 65C02
  software path against the WPU fast-MMIO window for 32-bit mul/divmod
  and CRC-32/CRC-16 over real buffers; the demo prints cycles and the
  measured speedup (for example ≈10× mul, ≈16× divmod, ≈6–9× CRC).

## Leg 4 — live dynamic module swap (HOST, PTY USB-CDC loopback)

`firmware/wpu-rp2350/tests/host_cdc_daemon.c` is the host twin of
`pico/main.c`: it runs the **real** device stack (`wpu_usb_cdc` framed
transport + `wpu_proto` + `wpu_rp2350_bridge` + the `wpu-runtime`
verifier/VM) against a PTY master and prints the slave path.  The demo
client then drives, over the PTY (the same byte stream a Pico 2 WH
exposes on `/dev/ttyACM*`):

1. `PING` / `CAPS` (board caps, slot 5) / `ECHO` integrity;
2. load the **streaming CRC-32** module (chunked `LOAD_BEGIN/CHUNK/END`),
   execute it on `"123456789"` (reference `0xCBF43926`) and on a
   300-byte input through the staged `EXEC_BEGIN/CHUNK/END` path;
3. atomically **replace** the module by loading a same-id image (the
   new result, the staged input length, is observed immediately);
4. prove a **truncated reload is refused** and the published image is
   untouched (no half-published module);
5. load and execute the **reducer** (length-aware sum) and the
   **byte-scanner** (nonzero-byte count over the staged window), then
   `LIST` must show exactly the three modules;
6. probe the **output ceiling** (`out_len` above the inline bound is
   refused with `OVERFLOW`) and verify the device stays healthy;
7. **unload isolation**: an unloaded module answers `NO_MODULE` while
   `PING`/`ECHO` and the remaining modules keep working, and after
   unloading everything the protocol still answers.

The whole choreography is executed twice — plain and under
`-fsanitize=address,undefined` — and the two transcripts and CDC byte
counters must be identical (ASan/UBSan clean).  With `--device` the
client runs the same full choreography against real hardware instead and
the leg is tagged **PHYSICAL** (no host CDC counters are available there);
the owner-gated flashing recipe is in `firmware/wpu-rp2350/README.md`.

## Leg 5 — firmware images (CROSS-BUILD)

`scripts/check-wpu-cross.sh` builds the default image and runs the
linked-ELF `a2stack` gate; the demo then builds `WPU_GH20_PREDICT=ON`
into a second tree.  For both images it reports the berkeley
`text`/`bss`, `.uf2` bytes and sha256 (the OFF/ON hashes reproduce the
GH #20 closeout values) and the stack headroom
(`__StackTop-__StackBottom ≥ worst modeled chain + 1024 B margin`).
Without `PICO_SDK_PATH` the leg prints the explicit
`WPU-PICO-SKIP` verdict instead of silently passing.

## Determinism

The table and JSON contain no timestamps, host paths, or PTY names;
every leg is either deterministic by construction (seeded streams, fixed
inputs) or checked twice by the demo itself (EMU cycle profiles, ASan
transcript).  `--check` ends with a canonical JSON report; two runs must
be byte-identical, which is how the acceptance gate exercises it.

## Troubleshooting

* `PICO_SDK_PATH` unset → leg 5 reports `WPU-PICO-SKIP` and the demo
  still passes; export the pinned 2.1.1 SDK for the full run.
* `cc65 toolchain missing` → run `tools/a2-seed-worktree` on the
  worktree (links `toolchains/.install`).
* `a2emu65 not found` → add `~/wozix/tools`
  to `PATH` or set `A2EMU65`.
* `--device` needs read/write on the tty and no other process holding
  it (`wpuctl`, `screen`, ModemManager).
