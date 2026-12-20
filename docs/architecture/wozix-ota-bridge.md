# wozix-ota-bridge — manifest/1 → A/B slot packages (A2-2212)

HOST-only bridge between the two existing wozix OTA halves. No guest
code, no card/serial access, no cryptography reimplemented.

## Why this exists

Trunk already had both halves, but they did not interoperate:

| Tool | Schema | Slot | Rollback | Target |
|---|---|---|---|---|
| `tools/wozix-update.py` (A2-2021) | `wozix-update/manifest/1` | none | none | Drive 4 (`unit: 4`) only |
| `tools/wozix-sysupdate.py` (A2-2039) | `wozix-sysupdate/manifest/2` | A/B | `rollback_index` + BCB floor | A/B slots |
| `tools/a2-ota-pack.py` (A2-2106) | manifest/2 bundle | A/B | via sysupdate | A/B slots |

A manifest/1 release is a verified Drive-4 image, but it carries no slot
or rollback binding, so it can never be staged into an A/B slot safely.
`tools/wozix-ota-bridge.py` (A2-2212) closes that gap by delegating
verification and signing to the two canonical tools via subprocess —
the same pattern `a2-ota-pack.py` uses for `wozix-sysupdate.py`.

## Commands

```sh
# Verify a signed manifest/1 fail-closed, then re-pack the same image
# as a signed, slot-bound manifest/2.
wozix-ota-bridge.py convert --manifest rel.json --image wozix.hdv \
    --slot B --rollback-index 3 --signing-key release.pem \
    --pubkey release.pub [--out slot.json]

# Schema-guarded verification of a manifest/2 slot package.
wozix-ota-bridge.py verify --manifest slot.json --image wozix.hdv \
    --slot B --pubkey release.pub [--bcb bcb.bin]
```

## Invariants

1. **Verify before re-pack.** `convert` runs `wozix-update.py verify`
   first (signature, whole-image SHA-256, every 64-KiB chunk, `unit != 1`).
   Any failure aborts; nothing is signed. A signed source without
   `--pubkey` is refused (trust unestablished); `--allow-unsigned`
   converts integrity-only and re-signs under the new key.
2. **Release identity is preserved.** The manifest/2 inherits
   `commit`, `source_date_epoch` and `version` from the manifest/1;
   only `slot` and `rollback_index` are new, supplied by the caller.
3. **Schema confusion is refused both ways.** `convert` accepts only
   `wozix-update/manifest/1` (a manifest/2 is already slot-bound);
   `verify` accepts only `wozix-sysupdate/manifest/2` (a manifest/1 has
   no slot/rollback binding and must be converted first).
4. **All slot/rollback/tamper/truncation rules live in
   `wozix-sysupdate.py`.** `verify` delegates, so wrong slot, flipped
   bytes, truncated image/manifest, wrong key, and
   `rollback_index < BCB min_rollback` are refused by the canonical
   implementation, not a second copy of the rules.
5. **Exit codes:** 0 ok, 1 refused/verification failed, 2 usage.

## Tests

`tools/test-wozix-ota-bridge.py` (wired into
`scripts/test-host-scripts.sh`) drives the CLI over seeded keys and a
deterministic 16 MiB payload: happy-path conversion, schema confusion
both ways, bad slot, tampered image/manifest/source, attacker key,
wrong slot, truncated image/manifest, BCB rollback floor (refused below,
accepted at floor on the inactive slot), and unsigned-source handling.
A2-2484 also locks the bridge's bounded strict JSON schema reader
(duplicate/non-finite keys refused), u32 `--rollback-index` bound,
refusal to overwrite the source manifest/image/signing key with `--out`,
and fail-closed handling of empty `--bcb`/`--keyring`/`--out` paths.
It must pass twice; `SKIP` is not a pass.

## Out of scope

Guest `sysupdate` writer/boot selector (A2-2192 design), physical
slot-to-unit mapping, keyring rotation policy (A2-2141), and any card
flashing. This bridge only produces and checks host-side manifests.
