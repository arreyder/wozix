# WPU Slot-1 Core-0 MicroSD Module Cache (GH #104 Slice 1 A2-4134 + Slice 2 A2-4161)

**Status:** Slice 1 HOST-qualified cache core, prep/verify CLI, and owner prep
guide; Slice 2 HOST-qualified Slot-1 runtime protocol wiring (`RT_LOAD_CACHED`,
CAPS bit 6, transparent `$C090` fallback and optional write-through).
**Nothing flashed; no hardware or MAME run was performed.** This is Slice 1+2 of
GH `#104`: an 8.3-compatible FAT32 content-addressed layout, a pure-C cache
core that reuses the existing `wpu_mod_v1` parser/verifier and Slot-1 SHA-256,
a prep/verify tool, this guide, and the Slot-1 runtime protocol integration.
Physical Core-0 SDIO/FatFs driver wiring (`FF_USE_LFN=0`, card detect, mount,
DMA/IRQ policy) and on-card qualification are deliberately **Out of Scope — Slice 3**.

## Slice 2 finalized Slot-1 protocol numbers (A2-4161)

- **Opcode:** `WPU_S1F_OP_RT_LOAD_CACHED = 0x1B` (additive; existing runtime
  opcodes `0x10..0x1A` and legacy `1..8` are unchanged). Reserved runtime
  opcodes `0x1C..0x1F` still fail closed `WPU_RT_ERR_UNSUPPORTED`.
- **CAPS bit:** `WPU_S1F_CAP_SD_CACHE = 0x40` (bit 6, additive; previously
  reserved). Advertised **only** when a valid `wpu_sd_store_ops_t` backend is
  attached, the cache object is linked, and the **Core-0-cached** `is_present()`
  result is 1. Core 1 reads the cached flag only and never calls store/FatFs
  callbacks. Attach with `wpu_rt_fast_attach_sd(f, ops)` (`NULL` detaches);
  refresh cached presence on Core 0 with `wpu_rt_fast_sd_present_refresh(f)`
  (also refreshed once at each RT job start on Core 0).
- **Request frame:** exact 40-byte little-endian frame from section 2
  (`module_id u32`, `version u32`, `expected_sha256[32]`). Wrong length returns
  `WPU_RT_ERR_BAD_PAYLOAD` with RESULT = `WPU_SD_ERR_PARAM`.
- **Status/result mapping:** on `WPU_SD_OK`, the verified module is parsed,
  ceiling-checked, and atomically published into a runtime slot exactly like
  `$C090` `RT_LOAD_END`. On any error the active runtime slots and
  load/exec session stay untouched, the staging buffer is scrubbed, STATUS
  returns an explicit error, and RESULT carries the raw `wpu_sd_status_t`:
  `NO_CARD -> WPU_RT_ERR_CACHE_NO_CARD (18)`,
  `MISS -> WPU_RT_ERR_CACHE_MISS (19)`,
  `IO -> WPU_RT_ERR_CACHE_IO (20)`,
  `SIZE -> WPU_RT_ERR_CACHE_SIZE (21)`,
  `HASH -> WPU_RT_ERR_CACHE_HASH (22)`,
  `VERIFY -> WPU_RT_ERR_VERIFY (10)`, `PARAM -> WPU_RT_ERR_BAD_PAYLOAD (16)`.
  Any non-OK status means the 65C02 guest falls back to `$C090` streaming.
- **Write-through:** after a successful `$C090` stream load (`RT_LOAD_END`
  verify+publish), if a backend with `write_file` is attached, the runtime
  calls `wpu_sd_cache_store()` with the full SHA-256 of the streamed image.
  The result is ignored: absent cards, read-only stores and write errors never
  fail the stream load. Subsequent `RT_LOAD_CACHED` hits the cache without
  re-streaming.
- **Isolation:** all store callbacks (`is_present`, `read_file`, `write_file`),
  SHA-256, and `wpu_verify()` run on Core 0 only; the Core-1 bus loop, shadow
  bank, ISR and PIO reply path are unchanged and never touch SD I/O.
- **HOST tests:** `make -C firmware/wpu-rp2350 test-plain test-sanitize`
  (includes new CAPS/hit/miss/corrupt/verify/fallback/write-through cases in
  `tests/test_wpu_rt_fast.c`) plus the Slice 1
  `scripts/host-tests.d/test-a2-4134-wpu-sd-cache.py`.

## 1. Prepare the MicroSD card (owner steps)

Use a FAT32-formatted card (8.3 names only; the cache never creates long
names and needs zero LFN/Unicode support).

Linux:

```sh
sudo mkfs.vfat -F 32 -n A2WPU /dev/sdX1
sudo mkdir -p /mnt/a2wpu
sudo mount -o uid=$(id -u),gid=$(id -g) /dev/sdX1 /mnt/a2wpu
python3 scripts/prep-wpu-sd.py prep --dst /mnt/a2wpu build/modules/*.wpu
python3 scripts/prep-wpu-sd.py verify --dst /mnt/a2wpu
sudo umount /mnt/a2wpu
```

`uid=$(id -u),gid=$(id -g)` keeps the FAT32 mount writable by the invoking
user; alternatively run `prep`/`verify` with `sudo`. Linux vfat mounts derive
file modes from mount options and may reject `chmod` with `EPERM`/`ENOTSUP`;
`prep` tolerates those mode errors because FAT32 stores no Unix mode bits.

macOS Disk Utility:

1. Erase the card as **MS-DOS (FAT)** (Master Boot Record / 32-bit FAT; the
   visible volume label can be `A2WPU`).
2. Copy the prepared `/WPU` tree or run
   `python3 scripts/prep-wpu-sd.py prep --dst /Volumes/A2WPU module.wpu ...`
   then `python3 scripts/prep-wpu-sd.py verify --dst /Volumes/A2WPU`.

`prep` validates every input `wpu_mod_v1` header/CRC (magic, format version,
bounds, imports, exact length and code CRC-32), checks all intra-batch and
existing on-disk relpath conflicts before creating directories or writing any
file, computes full SHA-256, stores each module atomically as
`/WPU/<MODID8>/<SHA8>.WPU` using strict uppercase 8.3 temporary names
(`XXXXXXXX.TMP`), and atomically writes/replaces `/WPU/MANIFEST.TXT`.

Update contract: on a card whose `/WPU/MANIFEST.TXT` already exists and
verifies, `prep` merges the verified existing manifest entries with the new
inputs (incremental add/update; old content-addressed versions remain valid),
prunes unreferenced strict 8.3 `.WPU` files, and atomically replaces the
manifest. An existing malformed/corrupt manifest, or any unexpected file or
symlink under `/WPU`, fails closed before any write; remove a broken manifest
to rebuild from scratch. `verify` checks every manifest entry against disk
bytes (and header `module_id`/`version`), and exits non-zero if any file is
missing, corrupt, or extra under `/WPU`, if the manifest is a symlink or
malformed/tampered, or if a directory symlink is present. Full sandbox
bytecode verification (`wpu_verify`) still runs on every Core-0 cache hit;
`prep` does not bypass it.

### 8.3 layout

```text
/WPU/<MODID8>/<SHA8>.WPU     8.3 uppercase, 26 chars + NUL, no traversal
/WPU/MANIFEST.TXT            tabs: module_id version size sha256 relpath
```

- `MODID8`: 8 uppercase ASCII hex digits of `module_id`, MSB first.
- `SHA8`: 8 uppercase ASCII hex digits of `sha256[0..3]`, digest byte 0 first.
- `size`, `version`, `sha256`: decimal byte length, `wpu_mod_v1` header format
  version (u16 at offset 4, currently `1`, carried as a u32 in the request),
  and 64 lowercase hex SHA-256 digits.
- Files are opened by exact canonical path only; lowercase, long names,
  `.`/`..`, double separators and wrong extension are rejected
  (`wpu_sd_validate_path`).

## 2. `RT_LOAD_CACHED` frame and fallback contract

The fixed little-endian request frame is exactly **40 bytes**:

| offset | size | field | notes |
|---:|---:|---|---|
| 0 | 4 | `module_id` | u32 LE, must equal module header `module_id` |
| 4 | 4 | `version` | u32 LE, must equal module header format version (`1`) |
| 8 | 32 | `expected_sha256` | full SHA-256 digest of the cached file bytes |

`wpu_sd_encode_request()` / `wpu_sd_decode_request()` implement the codec;
decode rejects anything other than exactly 40 bytes as
`WPU_SD_ERR_PARAM`.

**Hit invariant (zero trust bypass).** Every cache hit must:

1. Bound the file size to `wpu_mod_v1`'s maximum image size (**4,208 B** =
   48 B header + up to 8×8 B imports + 4,096 B code) and reject truncated
   files (< 48 B) / oversized files as `WPU_SD_ERR_SIZE`.
2. Hash all loaded bytes with the existing shared SHA-256
   (`wpu_s1f_sha256`) and compare all 32 bytes in constant time against
   `expected_sha256` (`WPU_SD_ERR_HASH` on mismatch).
3. Parse/validate the `wpu_mod_v1` header, require header `module_id` and
   format `version` to match the request, and run the **full existing
   `wpu_verify()`** sandbox verifier (`WPU_SD_ERR_VERIFY` on mismatch or
   verifier failure).
4. On any miss, absent card, I/O/size/hash/verify/param error, scrub the
   destination buffer to zero and return the exact status:

| status | meaning | caller action |
|---|---|---|
| `WPU_SD_OK` | verified hit (or store persisted) | publish module |
| `WPU_SD_ERR_NO_CARD` | card absent | fall back to `$C090` streaming |
| `WPU_SD_ERR_MISS` | file not in cache | stream from guest, then optional write-through |
| `WPU_SD_ERR_IO` | read/write error or read-only card | fall back / continue streaming |
| `WPU_SD_ERR_SIZE` | truncated or > 4,208 B | fall back, never trust cached bytes |
| `WPU_SD_ERR_HASH` | SHA-256 mismatch | fall back; treat cache entry as corrupt |
| `WPU_SD_ERR_VERIFY` | bad header/id/version or verifier reject | fall back; never load into VM |
| `WPU_SD_ERR_PARAM` | null/short buffer or malformed 40 B frame | reject request |

`wpu_sd_cache_load()` / `wpu_sd_cache_load_frame()` implement this path over
the abstract `wpu_sd_store_ops_t` (`is_present`, `read_file`, optional
`write_file`). The optional `wpu_sd_cache_store()` write-through persists a
freshly streamed module **only after** its full SHA-256 matches the request,
header id/version match, and `wpu_verify()` passes; absent or read-only cards
degrade gracefully (`NO_CARD`/`IO`) without touching cached data. Callers
continue to use the `$C090` Slot-1 streaming fallback whenever the cache does
not return `WPU_SD_OK`.

## 3. Core-0 SDIO vs Core-1 `copy_to_ram` isolation invariant

Per `firmware/wpu-rp2350/pico/boards/a2pico2.h`, the standard A2Pico2 Slot-1
board's SD signals are **GPIO 34–40**: `SD_CLK=34`, `SD_CMD=35`,
`SD_DAT0..3=36..39`, `SD_CARD_DETECT=40` (4-bit DAT). These pins are unused
by the Slot-1 PIO bus (`GPIO0..27`) and the W5500/ETH SPI assignment.

- **Core 0 owns** SDIO/FatFs, card detect, cache path/read/write, SHA-256 and
  `wpu_verify()` execution, and publishes a verified module to the runtime
  slot/mailbox.
- **Core 1 remains dedicated** to the time-critical Slot-1 DEVSEL bus service
  and completion publication. Core 1 must **never** call FatFs/SDIO, hash a
  file, wait on flash/SD I/O, or run cache/verifier logic; the Slot-1 target
  uses `pico_set_binary_type(... copy_to_ram)` so flash misses cannot stall
  Core 1's bus loop. Cross-core handoff uses generation-tagged/atomic state
  (the existing fast-plane pattern), never shared mutable FatFs buffers.
- Slice 1/2 define this boundary with a storage-callback abstraction only. The
  physical Core-0 FatFs/SDIO driver, card-detect wiring, mount/unmount policy,
  stack/size gating, and target image integration are **Slice 3** work and
  require separate review; **no hardware flashing is authorized or performed
  here**.

## 4. HOST verification

```sh
python3 -I -B scripts/host-tests.d/test-a2-4134-wpu-sd-cache.py
```

The drop-in compiles `firmware/wpu-rp2350/tests/test_wpu_sd_cache.c` with
`-Wall -Wextra -Werror -pedantic` both plain and under
`-fsanitize=address,undefined -fno-sanitize-recover=all`, covering path/frame
validation, real `wpu_mod_v1` hits passing SHA-256 + `wpu_verify`, absent/miss/
I/O/size/hash/verify cases with destination scrub, unsafe bytecode rejection,
and store round-trip/read-only/absent degradation. It also runs
`scripts/prep-wpu-sd.py prep` + `verify` in temporary directories with
corruption, missing, extra-file, manifest-tamper, and invalid-header checks,
plus second-prep incremental add/update merge, stale-orphan pruning, pre-write
collision atomicity, strict 8.3 temp-name, symlink rejection, and simulated
`os.chmod` EPERM/ENOTSUP negative controls. Zero MAME boots, zero hardware
access, zero flashing.
