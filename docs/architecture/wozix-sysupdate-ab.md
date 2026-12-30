# wozix-update / `sysupdate` — signed A/B OTA design (A2-2039)

Status: **design + HOST reference tool**. No guest code exists yet. The guest
`sysupdate` writer and boot selector must byte-match the contract below. The
HOST tool `tools/wozix-sysupdate.py` is the executable reference. The tests are
in `scripts/test-wozix-sysupdate.sh` (39 deterministic checks) and
`tools/test-wozix-sysupdate.py` (unit suite). Host-side signing key rotation,
revocation and trust-policy keyrings are specified in
[wozix-ota-key-rotation.md](wozix-ota-key-rotation.md) (A2-2141). The guest
client design, host lifecycle FSM and fixed golden vectors are in
[wozix-ota-guest.md](wozix-ota-guest.md) (A2-2192); guest 65C02 code remains
out of scope.

This design builds on the A2-2021 single-image manifest (`wozix-update/manifest/1`,
branch `feat/a2-2021-wozix-update-manifest`, not yet on `main`). It adds **slot
binding**, an **anti-rollback index**, and a **boot control block**. The
schema is a new major (`manifest/2`), so neither verifier accepts the
other's files.

## 1. Slot layout (Drive-4 style)

| Item | Size | Notes |
|---|---|---|
| Slot A | 16,777,216 B (32,768 × 512 B ProDOS blocks) | one complete Drive-4 style volume |
| Slot B | 16,777,216 B | same geometry; never the running slot while being written |
| BCB | 512 B (one block) | boot control block, see §3 |
| Unit 1 (A2BENCH) | — | **never** an OTA target; `target.device` must be `drive4` |

The owner still has to decide how the two slots and the BCB map onto physical
card units or offsets (for example unit 4 = A and unit 5 = B, or one larger
backing image). The tool treats a slot as an opaque 16 MiB image. The BCB is
one block, so the guest updates it with a single block write.

## 2. Manifest `wozix-sysupdate/manifest/2`

The manifest is canonical JSON: keys sorted, compact separators, ASCII only.
The schema is closed at every level, so any unknown key is refused.

```
schema   "wozix-sysupdate/manifest/2"     product "wozix"
release  {commit: 40-hex, source_date_epoch: u32, rollback_index: u32, version?: str}
target   {device: "drive4", slot: "A"|"B"}
image    {size: 16777216, sha256: hex64}
chunk_size 65536
chunks   [256 × hex64]                     (chunk i = bytes [i*64K, (i+1)*64K))
signature {alg: "ed25519", key_id: sha256(pubkey SPKI DER), value: base64(64 B)}
```

**Signature scheme:** Ed25519 signs `canonical(manifest minus "signature")`.
Ed25519 is deterministic, so a re-pack produces identical bytes. The signature
covers `target.slot`, `rollback_index` and every chunk digest. Re-targeting or
editing a signed manifest therefore breaks the signature. `key_id` is
`sha256(public key SPKI DER)`; the trusted key is supplied either as one
`--pubkey` file or as a host keyring (`wozix-sysupdate/keyring/1`, see the
key-rotation design). Schema checks are strict (A2-2398): commit/key_id/digest
fields must be exact lowercase strings with no trailing newline or integer
coercion, integer fields reject booleans/floats, `version` is optional but
must be non-empty if present, `signature.value` must decode to 64 bytes, and
JSON loaders reject duplicate keys and non-finite constants; empty
`--signing-key`/`--keyring` CLI paths are refused rather than ignored. Direct
`verify_manifest` revalidates the schema and enforces BCB metadata invariants
before active-slot/rollback checks.

**Verify order (fail-closed):**
1. Schema check.
2. `key_id` matches the trusted key (a `--pubkey` file, or a keyring entry
   that is `active` or `retired`; unknown and `revoked` entries refuse).
3. Ed25519 signature check.
4. Slot binding: the manifest's slot equals the write target.
5. (With a BCB) not the active slot, and `rollback_index` ≥ `min_rollback`.
6. Image size is exactly 16 MiB.
7. Each chunk digest, then the whole-image digest.

The guest checks each chunk while it streams it, so a bad chunk is rejected
before the next one is written.

## 3. Boot Control Block (512 B, little-endian)

| Off | Field | |
|---|---|---|
| 0 | `"WZBC"` | magic |
| 4 | u8 version = 1 | |
| 5 | u8 active | 0 = A, 1 = B |
| 6 | u8 booted | slot chosen at last boot, `0xFF` = none |
| 7 | u8 pad | |
| 8 | u32 min_rollback | monotonic, only raised by commit |
| 12 / 52 | slot A / slot B: u8 state, u8 tries, u16 pad, u32 rollback_index, 32 B sha256 | state 0 = empty, 1 = pending, 2 = good, 3 = bad |
| 508 | u32 CRC32 of bytes 0–507 | |

The guest rejects a BCB that has the wrong length, a bad CRC, a bad magic or
version, a reserved pad/reserved byte that is nonzero, or an out-of-range
field. In that case it boots only a slot it can prove good. Otherwise it
enters recovery. The host `bcb-validate` command additionally enforces the
rollback/boot metadata invariants of
[wozix-ota-guest.md](wozix-ota-guest.md) §2.1: active slot is `good` with
`tries = 0`, `min_rollback` equals the active slot's `rollback_index`, at
most one `pending` slot, pending `rollback_index >= min_rollback`, non-pending
`tries = 0`, and a `booted` slot is `pending` or `good`.

## 4. Update and rollback rules

1. **Stage:** after a full verify, the guest writes the image into the
   **inactive** slot. Then it rewrites the BCB once to mark that slot
   `pending`, with `tries = 3`, the manifest's `rollback_index` and the image
   SHA. Staging into the active slot is refused.
2. **Boot select** (pure function `boot_select`):
   - A `pending` slot with `tries = 0` becomes `bad`.
   - A `pending` slot with tries left is booted, and `tries` drops by 1.
   - Otherwise the selector boots the `active` slot if it is `good` and its
     rollback index ≥ `min_rollback`. Failing that, it boots the other `good`
     slot.
   - Failing that, there is no bootable slot and the guest goes to recovery.
3. **Commit:** after a health check, userland runs `sysupdate commit`. The
   booted slot becomes `good` and `active`, and
   `min_rollback = max(min_rollback, slot.rbi)`.
4. **Automatic rollback:** if the new slot is never committed, it uses up its
   3 tries and becomes `bad`. The previous `good` slot then boots again. The
   test covers this.
5. **Anti-rollback:** any manifest with `rollback_index < min_rollback` is
   refused, even when its signature is valid. Releases that do not raise the
   index can be installed side by side.

## 5. Trust boundary

- **Trusted:**
  - The Ed25519 release public key, baked into the guest at build time. Host
    key custody, rotation and revocation policy use the reference keyring in
    [wozix-ota-key-rotation.md](wozix-ota-key-rotation.md); embedding the
    keyring and its lifecycle into guest firmware remains future work.
  - The BCB's integrity is assumed, not authenticated: CRC32 catches corruption
    but not a malicious edit.
  - The `boot_select` code and the active slot's kernel.
- **Untrusted:** the transport (serial, UDP, NBD, FujiNet), the manifest file
  until its signature is checked, the image bytes until their digests are
  checked, and the inactive slot's contents.
- **Not defended:** someone with physical write access to the card, who can
  rewrite the BCB or both slots. CRC32 is not a MAC, and there is no secure
  boot ROM. On an Apple //e this is accepted. Anti-rollback stops replay of old
  signed images over the update path, not an attacker with physical access.

## 6. HOST tool

`tools/wozix-sysupdate.py` provides these commands: `keygen`, `keyring-init`,
`keyring-add`, `keyring-rotate`, `keyring-revoke`, `keyring-show`, `pack`,
`verify` (`--bcb` turns on the rollback and active-slot rules), `bcb-init`,
`bcb-show`, `bcb-validate`, `bcb-stage`, `bcb-boot` and `bcb-commit`. `pack`
accepts optional `--keyring` to require an `active` signing key; `verify` and
`bcb-stage` accept exactly one of `--pubkey` or `--keyring`. Its only
dependencies are Python 3 and `openssl` (pkeyutl `-rawin`).

The mutating BCB commands (`bcb-init`, `bcb-stage`, `bcb-boot`,
`bcb-commit`) accept `--dry-run`: they perform the same schema/signature/
slot/rollback-validation work, compute the resulting `bcb_view`, and never
create or modify the BCB file. Dry-run JSON results add `dry_run: true` and
`bcb_written: false`; text output is prefixed `dry-run` and notes the BCB
was left unchanged (or not written for `bcb-init`). Read-only commands
(`bcb-show`, `bcb-validate`, `verify`) reject `--dry-run` as a usage error.

Every command accepts `--json`. `bcb-show` and `keyring-show` always emit
their JSON views; the other commands emit one compact canonical
`wozix-sysupdate/result/1` object on success (`command`, `ok`, and
command-specific fields such as `slot`, `rollback_index`, `sha256`,
`key_id`, `manifest_sha256`, `bcb_view`). `pack --json` requires `--out` so
the manifest file and the JSON result never share stdout. Failures remain
non-zero exit 1 with the diagnostic on stderr and no success JSON on stdout;
usage errors exit 2.

Exit codes: 0 ok, 1 refused, 2 usage.

`scripts/test-wozix-sysupdate.sh` uses seeded keys and seeded 16 MiB images.
It covers:
- valid packs, including a byte-identical re-pack;
- tampering: a flipped image byte, edited signed body, slot, chunk or
  device fields, an unknown key, a wrong key and an attacker-signed manifest;
- wrong slot and invalid slot;
- truncation: images 1 byte short and half size, an oversized image, a cut
  manifest and a 511-byte BCB;
- the A/B lifecycle: stage, boot, fallback after tries run out, commit, the
  rollback refusal and the active-slot refusal.

`tools/test-wozix-sysupdate.py` also covers the keyring schema, canonical
keyring output, active/retired/revoked verification, the active-key `pack`
gate, rotation and CLI fail-closed errors, plus (A2-2270) `--json` results
for the CLI surface, tampered payload/signature rejection with no JSON on
failure, the distinct downgrade/rollback guard through `verify --bcb` and
`bcb-stage`, `bcb-validate` metadata invariants, strict BCB reserved-byte
checks, and the committed golden BCB snapshots. A2-2329 adds `--dry-run`
coverage for init/stage/boot/commit previews without file mutation,
idempotent boot previews, tampered signature/hash and active-slot/
rollback-floor refusals that leave the BCB byte-identical, and usage guards
on read-only commands. A2-2398 adds strict schema type/anchor/version/
signature-length checks, duplicate/non-finite JSON refusal, clean CLI schema
error output, empty-version refusal, and direct `verify_manifest` schema/BCB
metadata fail-closed tests. A2-2484 adds fail-closed output hardening: all
manifest/BCB/keyring writes and keygen outputs use a unique temp file in
the destination directory, fsync + `os.replace` (ignoring pre-planted
legacy `.new` symlinks and replacing output symlinks without touching their
targets; private keys are installed 0600); `pack`, `keygen` and
`keyring-init` refuse same-path input/output collisions; schema validation
requires canonical base64 signature and keyring pubkey encodings and bounds
manifest/keyring reads; and `bcb-boot` refuses no-bootable state without
writing. Tests cover atomic failure cleanup, symlink victims, collision
preservation and canonical-base64/size-bound refusals.

## 7. Out of scope / next steps

- Guest `sysupdate` writer and boot stub (65C02), including streaming SHA-256
  on the guest.
- Mapping slots and the BCB to physical units.
- Guest-side keyring embedding and network revocation distribution (host-side
  keyring rotation/revocation is specified in
  [wozix-ota-key-rotation.md](wozix-ota-key-rotation.md)).
- A delta flash that reuses A2-2021 `diff` chunk sets.
- Merging the A2-2021 `manifest/1` tool with this one.
