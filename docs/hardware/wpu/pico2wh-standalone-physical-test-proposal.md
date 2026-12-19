# First standalone spare Pico 2 WH physical test — proposal (A2-1912)

**Status:** proposal only. Everything below is **HOST / EMU(a2emu65) /
MODEL / CROSS-BUILD** evidence plus an operator procedure. **Nothing has
been flashed, no `/dev/ttyACM*` has been opened, and the A2-1912 hardware
freeze remains in force until the owner explicitly lifts it.** The images
exist only as files; this document is the request to run them.

## 1. Scope and hardware isolation preconditions

- Target: the **spare Raspberry Pi Pico 2 WH**, connected to `bench-a` by
  **USB-C only** (BOOTSEL for flashing, USB CDC for the test). It is
  **not** plugged into any Apple II slot and carries no carrier overlay.
- Untouched during the whole test: **Slot 4 A2FPGA, Slot 5 A2Pico2
  SmartPort, Slot 6 stock CoGS firmware 1.51, `/dev/ttyUSB0`**, and the
  physical //e bench. If any of those are needed, this test is not the
  caller — abort instead.
- The cogs-open image (`wpu-rp2350-cogs-open-firmware.uf2`) is
  **explicitly NOT part of this standalone test**: its pin map is a
  placeholder guarded by `NEEDS-PHYSICAL-CONTINUITY-CHECK` and it may not
  be installed or driven until the metered per-net continuity probe has
  been done on a carrier.
- Budget: owner-present session, one board, USB-only power. No Apple II
  bus exposure at any point, so an image bug cannot back-drive the //e.

## 2. Artifacts and exact hashes

Built from the single consolidated head `feat/a2-1912-rp2350-consolidated-pico2wh`
with pinned pico-sdk 2.1.1 (`PICO_BOARD=pico2`, `WPU_PICO_USB_STDIO=ON`,
Release); every hash below reproduced identically across two clean gate
runs (`scripts/check-wpu-cross.sh` ×2 byte-identical).

| image | bytes | sha256 | a2stack |
|---|---:|---|---|
| `wpu-rp2350-firmware.uf2` **OFF (primary)** | 64,512 | `23b5bd147060072fd58c3848e715c4efac6cf52ce3ff8fe1b9e0191c0222a5f3` | 4,096 ≥ 1,264 + 1,024 |
| `wpu-rp2350-firmware.uf2` **ON (secondary A/B)** | 82,432 | `d332f9763a4056308f7964bd94acccbfbfc0f990148531cf914f4040d6a739ff` | 4,096 ≥ 1,264 + 1,024 |
| ~~`wpu-rp2350-cogs-open-firmware.uf2`~~ (excluded) | 68,608 | `c0a9e4c7b16e3e318a0a83589e6c3ca5d05f24d0c6e8e41bdc76dbc2b9304c44` | 4,096 ≥ 1,264 + 1,024 |

ELF/`.map` and the frozen `SHA256SUMS.txt` live in
`[internal-coordination]` (the `.elf`
`.text/.rodata/.data/.bss` and the full manifest are in the A2-1912
report). Verify before anything else:

```sh
cd [internal-coordination]
sha256sum -c SHA256SUMS.txt          # every line must print OK
```

Deterministic rebuild (same hashes; `PICO_SDK_PATH` pinned 2.1.1):

```sh
make -C firmware/wpu-rp2350 pico BUILD=build/pico-off WPU_GH20_PREDICT=OFF
make -C firmware/wpu-rp2350 pico BUILD=build/pico-on  WPU_GH20_PREDICT=ON
# or the gated variant: PICO_SDK_PATH=... CMAKE_BUILD_PARALLEL_LEVEL=4 \
#   bash scripts/check-wpu-cross.sh    # rebuilds + stack-gates OFF/ON/cogs
```

## 3. Owner-authorized procedure

### 3.1 Pre-flight (no writes)

1. `sha256sum -c SHA256SUMS.txt` in the artifacts dir (step above).
2. Confirm the board identity **before** touching anything:
   `lsusb | grep -i raspberry` (or `RP2`), `lsblk -o NAME,LABEL,SIZE,TRAN`
   — the flash volume must be labelled **`RP2350`** and be a removable
   USB disk. If you do not see that label, stop: you are not holding the
   spare Pico 2 WH.
3. Ensure no other process owns the CDC device
   (`fuser -v /dev/ttyACM*`; `wpuctl`/`screen`/ModemManager closed).

### 3.2 Flash (only after the owner lifts the freeze)

1. Hold **BOOTSEL**, plug the USB-C cable into `bench-a`, release BOOTSEL;
   the `RP2350` mass-storage volume mounts.
2. Copy the **OFF** image: `cp wpu-rp2350-firmware.uf2 <RP2350>/`
   (use the OFF hash from §2). The board reboots itself when the copy
   completes.
3. Wait for CDC enumeration: `ls -l /dev/serial/by-id/` must show the
   Pico (e.g. `usb-Raspberry_Pi_Pico_2_WH__…-if00`). `/dev/ttyACM0` or
   `/dev/ttyACM1` is fine; do not force a name.
4. Optional secondary A/B: repeat 1–2 with the **ON** image (same
   procedure; keep the OFF board state by re-flashing OFF afterwards).

### 3.3 Verification (the actual test)

Run the 17-step choreography against the real board:

```sh
PICO_SDK_PATH=…/pico-sdk-2.1.1 \
  scripts/demo-weekend-wpu.sh --device /dev/ttyACM0   # exit 0 = pass
```

It drives, over the same framed protocol the PTY loopback used:

1. `PING`, `CAPS` (expect caps flags `ping…trace`, slot 5), `ECHO`;
2. chunked `LOAD_BEGIN/CHUNK/END` of the streaming CRC-32 module, one
   `EXEC` of `"123456789"` → result **`0xCBF43926`**, staged
   `EXEC_BEGIN/CHUNK/END` (300 bytes) → zlib oracle;
3. atomic same-id reload → new image answers immediately;
4. truncated reload → `TRUNCATED`, published image untouched;
5. reducer + byte-scanner modules execute to their host oracles;
6. `LIST` shows exactly the three ids;
7. output ceiling `out_len=253` → `OVERFLOW`, next `PING` still answered;
8. unload isolation: unloaded id → `NO_MODULE`, remaining modules and
   `ECHO` keep working; unload-all leaves the protocol responsive.

Optional if the ON image is under test: the boot self-test runs the
miniature crc32 submit/readback through the predictor before USB service;
the same 17-step choreography must pass unchanged.

### 3.4 Reconnect / power-cycle check

Unplug/replug USB (or move to another port) and re-run only the `PING` /
`CAPS` / `ECHO` prefix plus one `EXEC`; the board must re-enumerate and
answer without re-flashing.

## 4. Pass / fail acceptance criteria

**Pass** requires all of:

- `sha256sum -c SHA256SUMS.txt` → all OK before flashing;
- `scripts/demo-weekend-wpu.sh --device /dev/ttyACM*` → exit code 0 with
  every one of the 17 steps reporting its exact oracle above;
- `0xCBF43926` for the single-frame crc32 EXEC and the staged-input
  result equal to the zlib oracle;
- `TRUNCATED`, `OVERFLOW`, and `NO_MODULE` observed in exactly the steps
  that request them, and `PING` answered immediately after each;
- reconnect check in §3.4 answers.

**Fail / abort** on: any step mismatch or nonzero exit; `NO_MODULE` for a
module that was just listed; `TRUNCATED` for a complete image; a
`OVERFLOW` that takes the device down (no `PING` afterwards); missing
`/dev/ttyACM*` enumeration; USB brownout/reboot loops; or any sign that a
non-spare device is on the port. On fail: stop, keep the transcript, and
do not re-flash without owner direction.

**Recorded for this proposal:** the same choreography on the host CDC
twin (PTY loopback, **HOST**) is plain/ASan-identical with digest
`b66bd0f636a770359c40b8b9a4291c9a0e18b6ef5b3ac672f006fc6bef32b268`
and CDC counters `in=1962 out=575, rx_overflow=0, tx_backpressure=0`
(host-side chunking; the device transcript is the oracle, not those
counter values). On real hardware expect different timing and counters —
the acceptance criterion is the step-by-step transcript, not the digest.

## 5. Risks and instant recovery

- **Electrical:** USB-only power and data; the board is not in a slot, so
  there is no Apple II bus to back-drive. Worst case is a dark Pico.
- **Un-brickable by construction:** BOOTSEL lives in the RP2350 mask ROM;
  a malformed application `.uf2` cannot prevent entering BOOTSEL and
  re-flashing.
- **Rollback / wipe:** equip `flash_nuke.uf2` (or any stock Pico 2 /
  MicroPython image) in the session; hold BOOTSEL, copy it to `RP2350`,
  and the board returns to a blank flash. Re-flash OFF to resume.
- **Brownout watch:** if the board re-enumerates repeatedly or drops CDC
  under load, switch to a powered hub or another port and abort if it
  persists.
- **Freeze discipline:** this document is a proposal; no step above may
  run until the owner says the freeze is lifted, and no automation in the
  repo performs any of them.
