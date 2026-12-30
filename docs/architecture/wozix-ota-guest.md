# wozix update / `sysupdate` — guest client design, FSM and golden vectors (A2-2192)

Status: **guest-client design + HOST reference state machine and vectors**.
No guest 65C02 code, card writes, MAME/Docker runs or physical hardware
access are part of this change. The wire formats and trust policy remain
owned by the existing OTA work:

- [wozix-update-ota.md](wozix-update-ota.md) — manifest/1 Drive-4 signed
  release manifests (A2-2021);
- [wozix-sysupdate-ab.md](wozix-sysupdate-ab.md) — manifest/2 signed A/B
  OTA, 512-byte BCB, boot selection and rollback (A2-2039);
- [wozix-ota-ab.md](wozix-ota-ab.md) — bundle wrapper contract (A2-2106);
- [wozix-ota-key-rotation.md](wozix-ota-key-rotation.md) — host keyring
  rotation/revocation (A2-2141).

This document fills the remaining design gap — how the guest `sysupdate`
writer and boot selector consume that contract — and adds HOST-only
executable references for the complete lifecycle:

| Artifact | Purpose |
|---|---|
| `tools/wozix-ota-fsm.py` | Full A/B lifecycle state machine over the canonical manifest/2, Ed25519 and BCB primitives; scenario runner (`wozix-ota-sim/1`) |
| `tools/wozix-ota-vectors.py` | Deterministic golden-vector generator and host oracle verifier |
| `tests/vectors/wozix-ota/vectors.json` | Fixed synthetic vectors: key, two image recipes, manifest/1 + manifest/2 vectors, 7 BCB snapshots, 12 lifecycle steps |
| `tools/test-wozix-ota.py` | Pure-HOST unit/CLI tests for FSM, vectors, tamper rejection and invariants |

No manifest/2, manifest/1, keyring or BCB bytes change. Existing
`scripts/test-wozix-sysupdate.sh`, `scripts/test-wozix-sysupdate-unit.sh`,
`scripts/test-wozix-update.sh` and `tools/test-a2-ota-pack.py` remain the
canonical format/crypto gates; this work calls and re-verifies those tools
instead of creating a second crypto or schema authority.

## 1. Scope and trust boundary

The guest client has two cooperating pieces:

1. **`sysupdate`** — a userland command that verifies a signed manifest and
   streamed 16 MiB Drive-4 image, writes the inactive slot, marks it pending
   in the BCB, and later commits a healthy booted slot.
2. **Boot selector / boot stub** — code that runs before the slot kernel,
   validates the BCB, chooses one slot (or recovery), records the attempt,
   and transfers control to the chosen slot.

The trust boundary is unchanged from `wozix-sysupdate-ab.md`:

- **Trusted:** the Ed25519 release public key(s) baked into the guest at
  build time, the boot-selector code, and the active slot's kernel.
- **Untrusted:** transport (serial, UDP, NBD, FujiNet), the manifest until
  its signature is checked, image bytes until their digests are checked, and
  the inactive slot's contents.
- **Not defended:** an attacker with physical write access to the card or
  BCB. CRC32 catches torn/corrupted BCB writes, not malicious edits; an
  Apple //e has no secure boot ROM.

Unit 1 (A2BENCH) is never a target. The guest accepts manifest/2 only;
manifest/1 (`wozix-update/manifest/1`) is a single-image Drive-4 predecessor
and must be refused by the A/B `sysupdate` with a clear schema error. The
two schema versions cannot be confused.

## 2. Persistent state and device model

The physical mapping of A/B slots and the BCB onto card units or offsets is
still an owner decision (`wozix-sysupdate-ab.md` §1). The guest code sees an
abstract block device with:

| Region | Size | Access |
|---|---|---|
| Slot A | 16,777,216 B (32,768 × 512 B) | readable always; writable only when inactive |
| Slot B | 16,777,216 B | same |
| BCB | 512 B (one block) | single-block read/write |
| Unit 1 | — | never addressable as an OTA target |

The slot contents are opaque 16 MiB Drive-4 volumes. The BCB is the only
mutable boot state; its canonical little-endian layout (`WZBC`, version 1,
`active`, `booted`, `min_rollback`, two slot records, CRC32) is defined in
`wozix-sysupdate-ab.md` §3 and implemented by `wozix-sysupdate.py`.
Every BCB update is written as one 512-byte block; the guest checks the
CRC32 after writing and treats a failed read-back as a storage failure.

### 2.1 Reachable state invariants

For every state reached by the host FSM (and expected from a guest client):

- the active slot is `good` with `tries = 0`;
- `min_rollback == active slot rollback_index` (monotonic; raised only by
  commit of a booted slot whose index is at least the old minimum);
- `min_rollback` never decreases;
- a `pending` slot has `tries` in `0..3` (0 is the transient state after the
  third uncommitted boot, before the next boot marks it `bad`);
- `empty`, `good` and `bad` slots have `tries = 0`;
- at most one slot is `pending`;
- a non-active `good` slot may have `rollback_index < min_rollback`; it is
  retained as history but the boot selector must not boot it.

The host FSM checks these invariants after every scenario step and exposes
them through `Device.invariants()`.

## 3. Canonical manifest/2 bytes on the guest

Manifest/2 is closed-schema canonical JSON: keys sorted, compact separators
(`","`, `":"`), ASCII only, with a trailing newline in the manifest file.
The Ed25519 signature covers **the canonical manifest without the
`signature` member and without the trailing newline**. A guest writer must
reproduce those bytes exactly; it must not hash a pretty-printed or
reordered copy.

Fixed top-level order for the signed body (alphabetical, signature omitted):

```
chunk_size, chunks, image, product, release, schema, target
```

Nested object order:

```
image    sha256, size
release  commit, rollback_index, source_date_epoch [, version]
target   device, slot
```

`chunks` is exactly 256 lowercase 64-hex SHA-256 strings (64 KiB chunks);
`image.sha256`, `release.commit` (40 lowercase hex),
`signature.key_id` (64 lowercase hex) and `signature.value`
(base64 of 64 bytes) have the same closed formats as
`wozix-sysupdate.py`. `source_date_epoch` and `rollback_index` are u32;
`signature.alg` is `"ed25519"`; `target.device` is `"drive4"`;
`target.slot` is `"A"` or `"B"`.

The elaborated canonical manifest/2 body is under 18 KiB (the committed
vector is 17,724 bytes including its newline). A guest implementation may
either hold that bounded buffer plus an 8 KiB decoded chunk-digest table, or
reconstruct the canonical body incrementally into the SHA-512 message hash
used by Ed25519 verification. It must never trust `chunks` before the
signature verifies.

## 4. Guest verification and staging flow

`sysupdate stage` runs this fail-closed order (same as the host oracle,
with the guest adding streamed writing):

1. Read and validate the closed manifest/2 schema and bounds. Refuse
   manifest/1, unknown keys, wrong constants, non-canonical JSON, or a
   canonical length over the guest bound.
2. Look up `signature.key_id` in the build-time trusted key set. Unknown
   and revoked keys refuse; active and retired keys verify historical
   releases per `wozix-ota-key-rotation.md`.
3. Verify the Ed25519 signature over `canonical(manifest minus signature)`.
   A failed signature refuses before any target-slot write.
4. Check slot binding: `target.slot` must equal the requested write slot.
5. Read the BCB (length, CRC32, magic, version, field ranges). Refuse a
   corrupt BCB into recovery. Refuse if the target slot is the active slot,
   or if `release.rollback_index < min_rollback`.
6. Require the image to be exactly 16,777,216 bytes. Stream it into the
   **inactive** slot, hashing each 64 KiB chunk and the whole image
   incrementally. Verify each chunk digest as it completes (before relying
   on it) and reject a mismatch without touching the active slot; a
   partially written inactive slot is harmless because its BCB record is
   not pending.
7. Verify the whole-image SHA-256 matches `image.sha256`. Flush the slot
   data.
8. Write the BCB once with the target slot `pending`, `tries = 3`, the
   manifest's `rollback_index`, and the verified whole-image SHA-256.

Step 8 is the commit point for staging. Before it, a failure or power loss
leaves the active slot bootable and unchanged. `sysupdate verify` performs
steps 1–7 without writing; `sysupdate status` only reads and validates the
BCB.

The host oracle exposes the same operation as `Device.stage()` and refuses
atomically: a rejected manifest/key/slot/rollback/image leaves the BCB byte
identical.

## 5. Boot selector and rollback state machine

### 5.1 Boot sequence

Before loading a slot kernel, the boot selector reads and validates the
BCB. The canonical decision (`boot_select` in `wozix-sysupdate.py`) is:

1. For each slot in A-then-B order: if `state == pending` and `tries == 0`,
   mark it `bad` (persist before selecting).
2. For each slot in A-then-B order: if `state == pending`, decrement
   `tries`, set `booted` to that slot, persist the BCB, and boot it.
3. Otherwise consider the active slot first, then the other slot: boot the
   first slot that is `good` and has `rollback_index >= min_rollback`, set
   `booted`, persist, and boot it.
4. Failing all of the above, set `booted` to `0xFF`, persist, and enter
   **recovery**.

The selector writes the decremented tries / `booted` field before jumping
to the chosen slot. A torn BCB write is caught by CRC32; a corrupt or
unreadable BCB never selects a slot silently — the conservative guest path
is recovery (booting only a slot whose goodness can be independently proven
is an optional implementation detail outside this design).

### 5.2 Commit and health check

The boot selector never commits automatically. After the slot kernel,
storage and update service pass a platform health check, userland runs
`sysupdate commit`:

- the `booted` slot must exist and be `pending` or `good`;
- it becomes `good` with `tries = 0`;
- `active` becomes the booted slot;
- `min_rollback = max(min_rollback, slot.rollback_index)`;
- the BCB is written once.

Committing a booted active `good` slot is a byte-identical idempotent
no-op. Committing with `booted = 0xFF`, or a booted `empty`/`bad` slot, is
refused without writing the BCB. A power loss before commit leaves the new
slot uncommitted, so the next boot continues the retry countdown.

### 5.3 Slot state transitions

| Current (inactive slot) | Event | Result |
|---|---|---|
| `empty`, `bad`, or `good` | verified `stage` | `pending`, tries = 3, rbi/sha from manifest |
| `pending` (tries > 0) | `boot` | `pending`, tries − 1, `booted` = slot |
| `pending` (tries = 0) | `boot` | `bad` (then normal selection continues) |
| `pending` (booted) | `commit` healthy | `good`, tries = 0, active = slot, min_rollback raised |
| `good` (inactive) | verified `stage` | overwritten as `pending`, tries = 3 |
| active `good` | any `stage` | refused (active-slot rule) |

The active slot is never staged or erased by the update path. A new image
must have `rollback_index >= min_rollback`, so replaying an older signed
image is refused even with a valid signature.

### 5.4 Automatic rollback walk-through

Starting from active A (`good`, rbi 0, min_rollback 0) and staging B with
`rollback_index = 2`:

| Step | Action | `booted` | Slot A | Slot B | `min_rollback` |
|---|---|---|---|---|---|
| 0 | `init A` | none | good | empty | 0 |
| 1 | `stage B` | none | good | pending (tries 3, rbi 2) | 0 |
| 2 | `boot` #1 | B | good | pending (tries 2) | 0 |
| 3 | `boot` #2 (no commit) | B | good | pending (tries 1) | 0 |
| 4 | `boot` #3 (no commit) | B | good | pending (tries 0) | 0 |
| 5 | `boot` #4 | A | good | bad (rbi 2) | 0 |

The vector file pins the exact 512-byte BCB after each step. If instead
step 3 is followed by `commit`, B becomes active/good and `min_rollback`
becomes 2; staging v1 (rbi 1) into A is then refused as a rollback.

### 5.5 Recovery and corruption

- A BCB with wrong length, bad CRC32, bad magic/version, invalid slot state
  or out-of-range tries is refused; the boot selector enters recovery
  rather than guessing. Recovery tooling may inspect the raw device and
  re-stage a properly signed image; it must never bypass signature,
  slot-binding or anti-rollback checks.
- If `boot_select` finds no pending or eligible `good` slot, it persists
  `booted = 0xFF` and enters recovery. A non-active `good` slot with
  `rollback_index < min_rollback` is not bootable; only a signed image at
  or above `min_rollback` can restore a bootable inactive slot.
- If a pending slot exhausts tries, it becomes `bad` and is not selected
  again until a new verified stage overwrites it.

## 6. Guest `sysupdate` command contract (design)

The guest command is intentionally small; transport/network fetching is not
part of it. `manifest` and `image` are local paths or streams supplied by
the caller.

| Command | Behaviour | Exit |
|---|---|---|
| `sysupdate status [--json]` | Print validated BCB view (active, booted, min_rollback, slots); read-only | 0 ok, 1 corrupt BCB/device error |
| `sysupdate verify <manifest> <image> --slot A\|B` | Manifest/signature/key/policy/slot/BCB-rule and image digest checks; read-only | 0 verified, 1 refused |
| `sysupdate stage <manifest> <image> --slot A\|B` | Verify then write inactive slot and pending BCB record | 0 staged, 1 refused |
| `sysupdate commit` | Make the booted slot good/active and raise `min_rollback` | 0 committed, 1 refused |

Usage errors exit 2. The command never writes the active slot, never writes
unit 1, and never commits without a successful booted slot. The health
check that precedes `commit` belongs to the booting system (for example,
the init/update service reaches its readiness marker and then invokes
`sysupdate commit`); the boot stub itself does not call `commit`.

A guest client may add a diagnostic `sysupdate recover`/`status` wrapper in
its recovery environment, but any recovery write of slot metadata must
still enforce the same manifest/signature/rollback rules.

## 7. Trust anchor and keyring policy on the guest

At minimum the guest image bakes one or more Ed25519 release public keys
(44-byte SPKI DER, `key_id = sha256(DER)`) into a read-only trust table.
The payload cannot modify this table. For each candidate manifest:

- `signature.key_id` is compared against the baked table;
- `active` and `retired` entries may verify existing releases;
- `revoked` and unknown keys are refused before signature/image work;
- `pack`/keyring rotation is a host activity
  (`wozix-ota-key-rotation.md`); rotating a guest trust anchor requires
  shipping a new trusted firmware/recovery image through a channel that is
  itself trusted, not an ordinary payload update.

Embedding the full host keyring format, writable guest key storage, a
network revocation feed or multi-signature threshold is future work and is
out of scope here. The vector key is a synthetic test key only.

## 8. Host reference FSM and golden vectors

### 8.1 `tools/wozix-ota-fsm.py`

The tool loads the canonical `wozix-sysupdate.py` module and delegates
manifest schema, Ed25519, image hashing, BCB encoding/decoding and
`boot_select` to it; it adds only the persistent lifecycle:

- `Device.initial(active)`, `Device.from_bcb_bytes(raw)` — byte loading
  enforces canonical BCB rollback/boot metadata (`validate_bcb_metadata`)
  after CRC/schema decoding (A2-2398);
- `Device.stage(manifest, image, slot, pub=... | keyring=...)` — atomic
  refusal; verified success marks pending; BCB metadata invariants are
  enforced before staging;
- `Device.boot()` — canonical selection, returns selected slot or recovery
  (kept as the pure selector oracle over all CRC-valid states);
- `Device.commit()` — canonical commit; atomic refusal; BCB metadata
  invariants are enforced before and after mutation;
- `Device.invariants()`, `Device.bcb_bytes()`, `Device.bcb_hex()`,
  `Device.view()`.

CLI `simulate --scenario FILE [--out FILE]` runs a `wozix-ota-sim/1`
document with `init` state `active` (default A) and `stage`/`boot`/`commit`
steps carrying explicit `expect` values. It writes a deterministic result
JSON (`wozix-ota-sim-result/1`) with trace, failed step index and final BCB
view/hex; exit 0 all expectations met, 1 mismatch/refusal, 2 bad
scenario/usage. Scenario JSON rejects duplicate keys and non-finite constants
(A2-2398); output write failures return clean exit 2 without a traceback.
File paths in steps are resolved relative to the scenario file.

### 8.2 Golden vectors

`tests/vectors/wozix-ota/vectors.json` (`wozix-ota-vectors/1`, 76,605
bytes) contains:

- `key`: deterministic Ed25519 test key (`key_id`
  `31b40a6895876c13e8cc3ec163179120d0050a78865722a2c57ff0ccc55f815e`),
  public SPKI DER/PEM and the public seed string used to derive it;
- `images`: recipes and whole SHA-256 for two deterministic 16 MiB images
  (`sha256-block-stream-v1`: each 64 KiB chunk is a per-chunk 32-byte
  SHA-256 prefix plus a seeded 65,504-byte tail);
- `manifests`: signed `manifest/1` v1 (compatibility), manifest/2 v1 slot A
  (rbi 1) and manifest/2 v2 slot B (rbi 2), with SHA-256 pins;
- `bcb_snapshots`: canonical 512-byte BCB hex for `initA`, `stagedB`,
  `boot1B`, `boot2B`, `boot3B`, `rollbackA` (B bad, A good) and `commitB`
  (B active, min_rollback 2), with SHA-256 pins;
- `lifecycle`: `rollback` (6 steps: stage then 4 boots, fallback A) and
  `commit` (6 steps: stage, boot, commit, refused old-rbi stage, boot B).

`tools/wozix-ota-vectors.py generate --out FILE` rebuilds the vector
deterministically from fixed seeds using the canonical CLI tools and the
FSM. `verify --file FILE` independently checks the schema, re-derives the
test key from the seed, validates the public DER/PEM/key_id, regenerates
both images, runs the manifest/1 CLI oracle and manifest/2 canonical
verifier, checks all pins, decodes/round-trips every BCB snapshot, and
replays both lifecycle sequences against the snapshots. Any mutation of a
manifest, signature, key, recipe, BCB byte, pin or lifecycle step is
refused.

### 8.3 Host tests

`tools/test-wozix-ota.py` (wired into `scripts/test-host-scripts.sh` and
`scripts/test-trunk-ci.sh --host-only`) covers:

- committed vector file pin, canonical oracle verification, deterministic
  regeneration (`generate` bytes equal committed file);
- tampered vector rejection for manifest body/chunk/signature, key id,
  image recipe, BCB snapshot/CRC, pins, schema and lifecycle expectations;
- exhaustive `boot_select` equivalence between the canonical function and
  `Device.boot()` over all slot state/tries/active/min_rollback
  combinations, including recovery;
- full rollback and commit/anti-rollback lifecycle against vector
  snapshots, atomic refusal, invariants and corrupt BCB rejection;
- A2-2398: CRC-valid BCB metadata enforcement on `from_bcb_bytes`/
  `commit`/`stage`, parity of `invariants()` pending/booted checks, strict
  scenario JSON (duplicate/non-finite refusal), bad schema fields and clean
  `--out` I/O exit 2;
- A2-2484: `Device.boot()` validates rollback/boot metadata before and
  after selection and leaves a CRC-valid metadata-invalid BCB unchanged on
  refusal (the exhaustive parity test asserts canonical equivalences for
  metadata-valid states and refusal for invalid ones), and `simulate`
  bounds scenario JSON at 1 MiB, `--out` writes atomically via a unique
  temp file (legacy `.new` symlinks cannot redirect it), refuses to
  overwrite `--scenario`, and rejects an empty `--out` path cleanly with
  exit 2;
- keyring path on the FSM (active verify/stage, revoked refusal);
- `wozix-ota-fsm.py simulate` CLI success/failure/schema exit codes.

## 9. Out of scope / next steps

- Guest 65C02 `sysupdate` and boot-selector implementation, including
  Ed25519 and SHA-256 routines on the Apple //e and exact memory budget.
- Physical mapping of slots/BCB to units or offsets (owner decision).
- Guest-side keyring storage/rotation/revocation distribution and secure
  boot; physical-access attacker defence.
- Delta/patch flashing (the manifest/2 layout is full-image), signed
  recovery images, network update transport, and MAME/EMU/hardware runs.
- Merging manifest/1 and manifest/2 tools (kept separate schemas).
