# wozix-update — signed A/B Drive-4 release manifests (A2-2021)

Stage 1 of the wozix OTA path. `tools/wozix-update.py` is the HOST half: it
builds, signs, verifies and diffs a release manifest for a qualified 16 MiB
workstation card. The guest half (`sysupdate`, the A/B writer that consumes
the manifest on the Apple) is out of scope here; this document is the
contract it will implement.

## Why A/B on Drive 4

The A2BENCH boot volume is SmartPort `unit: 1`. An update must never touch
it: a half-written boot volume bricks the bench with no way back. The
update target is therefore **Drive 4 (`unit: 4`)** only, and `unit: 1` is
refused hard by `pack` *and* `verify`, including in a manifest that has
been edited after signing (schema validation runs before signature
verification). The bench owner swaps to the updated Drive-4 image
deliberately; nothing here writes to a card.

## Manifest schema (`wozix-update/manifest/1`)

Canonical JSON: `json.dumps(sort_keys=True, separators=(",", ":"))`, one
trailing newline. Unknown keys are rejected, so a manifest is a closed
schema.

```json
{
  "schema": "wozix-update/manifest/1",
  "product": "wozix",
  "release": {
    "commit": "<40-hex main SHA>",
    "source_date_epoch": 1766000000,
    "version": "1.0.0"
  },
  "target": { "unit": 4, "device": "drive4" },
  "image": { "name": "wozix.hdv", "size": 16777216, "sha256": "<64-hex>" },
  "chunk_size": 65536,
  "chunks": [
    { "index": 0, "offset": 0, "size": 65536, "sha256": "<64-hex>" }
  ],
  "signature": { "alg": "ed25519", "key_id": "<64-hex>", "value": "<base64>" }
}
```

| Field | Rule |
|---|---|
| `schema` | exactly `wozix-update/manifest/1` |
| `release.commit` | full 40-hex git SHA of the qualified `main` tree |
| `release.source_date_epoch` | non-negative int; the build was reproducible at this epoch |
| `release.version` | optional non-empty string |
| `target.unit` | `4`; `1` is a hard refusal (A2BENCH boot volume) |
| `image.size` | exactly `16777216` |
| `image.sha256` | whole-image digest |
| `chunk_size` | `65536`; the chunk list must cover the image exactly, `index`/`offset`/`size` contiguous |
| `signature` | optional; Ed25519 over the canonical manifest *without* `signature` |

`signature.key_id` is `sha256(pubkey DER)`. Ed25519 is deterministic, so
packing the same image, commit, epoch and key twice yields byte-identical
manifests. Schema validation is strict: hex digests/commits must be exact
lowercase strings (no trailing newline or integer coercion), integer fields
reject booleans/floats, `signature.value` must decode to exactly 64 bytes,
and JSON loaders reject duplicate keys and non-finite constants (NaN/Infinity).

## Commands

```
wozix-update.py pack   --image wozix.hdv --commit <40-hex> --source-date-epoch N \
                       [--version V] [--signing-key release.pem] [--out m.json] [--json]
wozix-update.py verify --manifest m.json --image wozix.hdv \
                       [--pubkey release.pub] [--allow-unsigned] [--json]
wozix-update.py diff   --old old.json --new new.json \
                       [--old-image old.hdv --new-image new.hdv] [--json]
```

- **pack** hashes the image, builds the 256-chunk list and signs it when a
  key is given. `--unit 1` and any non-4 unit are refused; empty
  `--signing-key`/`--keyring`/`--version` values and malformed key files fail
  cleanly with exit 1 (no traceback).
- **verify** is fail-closed. It validates the schema, refuses `unit: 1`,
  requires a signature (or an explicit `--allow-unsigned` for integrity-only
  checks), checks `key_id`, verifies Ed25519, then the image size, whole
  SHA-256 and every chunk SHA-256. A bit flip, a truncated image, a wrong
  key, a missing chunk, malformed JSON/key bytes or a tampered signed body
  all exit 1; empty `--bcb`/`--keyring` arguments are not silently ignored.
- **diff** compares two manifests for changed 64 KiB chunks; with both
  images it also reports the exact changed 512-byte blocks and the delta
  speedup over the full 32,768-block flash (the numbers the writer needs to
  decide how much of Drive 4 to rewrite).

`--json` on pack/verify emits one compact canonical `wozix-update/result/1`
object on success (including `manifest_schema`, `manifest_sha256`,
`image_sha256`, `key_id`, `slot`, `rollback_index`, and `bcb_view` when a BCB
was checked). `pack --json` requires `--out` so the manifest file and JSON
result do not share stdout; a refusal still exits 1 with stderr diagnostics
and no success JSON.

## Signed A/B OTA front door (`manifest/2`, A2-2241)

`manifest/1` is a single-image release manifest without slot or rollback
binding. `wozix-update.py` also fronts the canonical signed A/B OTA contract
`wozix-sysupdate/manifest/2` (see
[wozix-sysupdate-ab.md](wozix-sysupdate-ab.md)) without reimplementing
cryptography or schema validation: it detects the explicit A/B flags and
delegates to `tools/wozix-sysupdate.py`, the canonical manifest/2
packer/verifier.

```
wozix-update.py pack   --image wozix.hdv --commit <40-hex> --source-date-epoch N \
                       --slot A|B --rollback-index N --signing-key release.pem \
                       [--version V] [--keyring kr.json] [--out slot.json] [--json]
wozix-update.py verify --manifest slot.json --image wozix.hdv --slot A|B \
                       (--pubkey release.pub | --keyring kr.json) [--bcb bcb.bin] [--json]
wozix-update.py diff   --old old.json --new new.json \
                       [--old-image old.hdv --new-image new.hdv] [--json]
```

- **pack** with `--slot`/`--rollback-index` emits a signed, canonical
  `wozix-sysupdate/manifest/2`: `target={device:"drive4", slot:A|B}`, u32
  `rollback_index`, 256 chunk digests and Ed25519 signature. `--signing-key`
  is mandatory for A/B manifests; `--keyring` requires the signing key to be
  `active`. Drive-4-only and 16 MiB image rules still apply; `unit: 1` is
  refused before delegation.
- **verify** detects `manifest/2` and enforces the canonical fail-closed order:
  schema, trusted key/`key_id` (exactly one of `--pubkey`/`--keyring`),
  Ed25519 signature, slot binding, BCB active-slot and anti-rollback rules
  (`--bcb`), then image size, every chunk SHA-256 and whole-image SHA-256.
  `--allow-unsigned` is refused for signed A/B manifests. Passing
  `--slot`/`--keyring`/`--bcb` for a `manifest/1` is refused because
  manifest/1 carries no slot or rollback binding.
- **diff** accepts any combination of `manifest/1` and `manifest/2` after
  canonical validation, comparing their normalized 64 KiB chunk digests.

## Delta flashing

The full image is 32,768 blocks of 512 B. The 256 chunk digests let a
writer verify each 64 KiB as it lands (resumable flash), and a manifest
diff quantifies how many 512-byte blocks a release actually changes — the
basis for writing only the changed blocks instead of all 32,768. The
digests are of the *new* image; the guest still has to hash the blocks it
is about to overwrite to confirm the delta, which is why the chunk list is
part of the signed manifest and not a side file.

## Safety invariants

1. Drive 4 only. `unit: 1` (A2BENCH) is refused everywhere.
2. A signed manifest is the only one the guest should trust; `verify`
   without a key fails closed.
3. The signature covers the whole manifest body, so `unit`, `commit`,
   `image.sha256` and every chunk digest are tamper-evident.
4. Verify before write: the guest must reproduce the image and chunk
   digests locally before the first block is committed.
5. No HOST step in this tool writes a card, opens MAME, Docker or serial.

## Tests

`scripts/test-wozix-update.sh` (HOST, ~2 s): deterministic synthetic 16 MiB
images and temp Ed25519 keys under one `mktemp` dir cleaned by `trap EXIT`.
It covers manifest/1 pack/verify/diff positives and fail-closed negatives
(bit flip, truncated image, wrong key, `unit: 1`, missing chunk, tampered
signed manifest), asserts byte-deterministic pack and verify output, and
leaks no `/tmp` files. It is wired into `scripts/test-host-scripts.sh`.

`tools/test-wozix-update.py` (HOST, ~14 s, A2-2241/A2-2270/A2-2398):
deterministic unit/CLI suite using seeded Ed25519 keys and deterministic
16 MiB images under one auto-cleaned temporary directory. It covers
manifest/1 schema/canonical/diff basics plus signed A/B manifest/2
pack/verify determinism and fail-closed negative signature, hash,
missing/unknown/attacker key, wrong-slot, active-slot, below-floor rollback,
keyring rotation/revocation, schema confusion, argument guards, and `--json`
pack/verify results for both manifest/1 and delegated manifest/2 (including
empty stdout on refusals). A2-2398 adds strict type/anchor/signature-length
schema guards, duplicate/non-finite JSON rejection, malformed OpenSSL
key-file clean failures, and empty `--signing-key`/`--version`/`--bcb`
guards. A2-2484 adds canonical-base64 signature validation, a 1 MiB
manifest read bound, atomic/symlink-safe manifest output, refusal to
overwrite the source image/signing key/keyring with `--out`, and `diff`
verification of supplied `--old-image`/`--new-image` against each
manifest's whole-image and per-chunk SHA-256 digests. It is wired into both
`scripts/test-host-scripts.sh` and `scripts/test-trunk-ci.sh --host-only`.
`wozix-ota-bridge.py` remains the explicit manifest/1 → slot-package
conversion tool ([wozix-ota-bridge.md](wozix-ota-bridge.md)).
