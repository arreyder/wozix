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
manifests.

## Commands

```
wozix-update.py pack   --image wozix.hdv --commit <40-hex> --source-date-epoch N \
                       [--version V] [--signing-key release.pem] [--out m.json]
wozix-update.py verify --manifest m.json --image wozix.hdv \
                       [--pubkey release.pub] [--allow-unsigned]
wozix-update.py diff   --old old.json --new new.json \
                       [--old-image old.hdv --new-image new.hdv] [--json]
```

- **pack** hashes the image, builds the 256-chunk list and signs it when a
  key is given. `--unit 1` and any non-4 unit are refused.
- **verify** is fail-closed. It validates the schema, refuses `unit: 1`,
  requires a signature (or an explicit `--allow-unsigned` for integrity-only
  checks), checks `key_id`, verifies Ed25519, then the image size, whole
  SHA-256 and every chunk SHA-256. A bit flip, a truncated image, a wrong
  key, a missing chunk or a tampered signed body all exit 1.
- **diff** compares two manifests for changed 64 KiB chunks; with both
  images it also reports the exact changed 512-byte blocks and the delta
  speedup over the full 32,768-block flash (the numbers the writer needs to
  decide how much of Drive 4 to rewrite).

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
It covers pack/verify/diff positives and fail-closed negatives (bit flip,
truncated image, wrong key, `unit: 1`, missing chunk, tampered signed
manifest), asserts byte-deterministic pack and verify output, and leaks no
`/tmp` files. It is wired into `scripts/test-host-scripts.sh`.
