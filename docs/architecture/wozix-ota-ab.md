# wozix signed A/B OTA — host packer contract (A2-2106)

HOST-only entry point: `tools/a2-ota-pack.py`. It is a thin wrapper
(bundle layout only) over the canonical implementation
`tools/wozix-sysupdate.py`; the full design is
[wozix-sysupdate-ab.md](wozix-sysupdate-ab.md) (A2-2039, manifest/2)
and the single-image predecessor is
[wozix-update-ota.md](wozix-update-ota.md) (A2-2021, manifest/1). Host-side
signing-key rotation and revocation are specified in
[wozix-ota-key-rotation.md](wozix-ota-key-rotation.md) (A2-2141).
The guest client design, host lifecycle FSM and fixed golden vectors are in
[wozix-ota-guest.md](wozix-ota-guest.md) (A2-2192).
This file states the contract for the `a2-ota-pack` names; where it
disagrees with `wozix-sysupdate-ab.md`, that file wins and this one
is wrong. Nothing here changes guest behaviour: the guest
`sysupdate` writer and boot selector do not exist yet and must
byte-match manifest/2 when they are built.

## Bundle

`a2-ota-pack.py pack ... --bundle-dir DIR` writes, next to the
`--out` manifest, a self-contained directory:

| File | Contents |
|---|---|
| `manifest.json` | canonical manifest/2 (see below) |
| `image.hdv` | the exact 16 MiB payload the manifest hashes |

`verify --bundle-dir DIR` is exactly `verify --manifest
DIR/manifest.json --image DIR/image.hdv`. Either form may also
take `--bcb` to enforce the rollback/active-slot rules. `verify`
takes exactly one of `--pubkey` or `--keyring`; `pack` and
`bcb-stage` also accept `--keyring` (see below). The wrapper
passes through the canonical `keyring-*` commands unchanged.

## Manifest (`wozix-sysupdate/manifest/2`)

Canonical JSON (sorted keys, compact separators, ASCII, closed
schema — unknown keys refused):

```
schema   "wozix-sysupdate/manifest/2"     product "wozix"
release  {commit: 40-hex, source_date_epoch: u32, rollback_index: u32, version?: str}
target   {device: "drive4", slot: "A"|"B"}
image    {size: 16777216, sha256: hex64}
chunk_size 65536
chunks   [256 x hex64]      chunk i = bytes [i*64K, (i+1)*64K)
signature {alg: "ed25519", key_id: sha256(pubkey SPKI DER), value: base64(64 B)}
```

## Slot layout (ProDOS/SmartPort Drive-4 images only)

| Item | Size | Notes |
|---|---|---|
| Slot A | 16,777,216 B (32,768 x 512 B blocks) | one complete Drive-4 style volume |
| Slot B | 16,777,216 B | same geometry; never written while running |
| BCB | 512 B (one block) | boot control block, CRC32-guarded |
| Unit 1 (A2BENCH) | — | **never** an OTA target; `device` must be `drive4` |

The physical mapping of slots/BCB onto card units or image offsets
is still an owner decision (see wozix-sysupdate-ab.md section 1).
The host tool treats a slot as an opaque 16 MiB image and never
opens a card, serial device or emulator.

## Signature scheme

Ed25519 over `canonical(manifest minus "signature")`, so the
signature covers slot binding, `rollback_index`, and every chunk
digest. Deterministic: re-packing identical inputs is
byte-identical. Key material is handled only by invoking the host
`openssl` (`pkeyutl -rawin`, already required by wozix-sysupdate);
all other logic is Python standard library. No new crypto is
vendored or implemented by this wrapper, and no secret ever enters
the bundle. `key_id = sha256(pubkey SPKI DER)` pins the trusted key.

Verify order is fail-closed: schema, key_id, Ed25519 signature,
slot binding, image size (exactly 16 MiB), whole-image SHA-256,
then every chunk SHA-256 — plus, with `--bcb`, not-the-active-slot
and `rollback_index >= min_rollback`. With `--keyring`, the
`key_id` must name a keyring entry whose status is `active` or
`retired`; unknown or `revoked` entries refuse before any image
bytes are hashed. With `--keyring`, `pack` additionally requires
the signing key to be `active` in that keyring.

## BCB and rollback

The 512-byte little-endian boot control block (`"WZBC"`, version,
active/booted slots, monotonic `min_rollback`, per-slot
state/tries/rollback_index/SHA-256, CRC32) is defined in
wozix-sysupdate-ab.md section 3 and owned by `wozix-sysupdate.py`
(`bcb-init/show/stage/boot/commit`, passed through unchanged by
this wrapper; the mutating commands accept `--dry-run` for rollback-safe
previews that leave the BCB file untouched).

1. **Stage** into the inactive slot only; BCB marks it `pending`
   with 3 tries.
2. **Boot-select**: pending with tries left boots (tries - 1);
   pending at 0 tries becomes `bad`; otherwise the good `active`
   slot boots. No good slot means recovery.
3. **Commit** (after a health check) makes the booted slot `good`
   and `active` and raises `min_rollback` to its index.
4. **Automatic rollback**: an uncommitted slot exhausts its tries
   and the previous good slot boots again.
5. **Anti-rollback**: `rollback_index < min_rollback` is refused
   even with a valid signature.

## Trust boundary

Trusted: the Ed25519 release public key baked into the future
guest (or the host keyring trust policy during host verification),
and the boot-selector code. Untrusted: transport, manifest and
image bytes until verified, inactive-slot contents. Not defended:
physical card access (CRC32 is not a MAC; an Apple //e has no
secure-boot ROM). Tests: `tools/test-a2-ota-pack.py` covers valid
bundles, tampering, truncation, wrong/attacker keys, wrong slot,
the BCB rollback lifecycle, and keyring passthrough through this
wrapper; keyring semantics are covered by the canonical unit suite.
A2-2484 adds bundle prevalidation before the canonical pack runs
(empty/missing `--bundle-dir` or `--out`, non-directory bundle path,
symlink entries, and same-file destinations are refused without partial
writes or stdout manifest leaks) plus same-file protection in the
confined copy path.

## Out of scope

Guest `sysupdate` writer/boot stub, physical slot-to-unit mapping,
guest-side keyring embedding/network revocation distribution (host
keyring rotation/revocation is covered by
[wozix-ota-key-rotation.md](wozix-ota-key-rotation.md)), delta
flashing, any card flashing or Unit 1 access.
