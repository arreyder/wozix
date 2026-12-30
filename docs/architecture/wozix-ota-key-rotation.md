# wozix A/B OTA — host-side signing key rotation and revocation (A2-2141)

Status: **HOST design + reference tooling**. This adds a signing trust policy
for the signed A/B OTA contract in
[wozix-sysupdate-ab.md](wozix-sysupdate-ab.md) and
[wozix-ota-ab.md](wozix-ota-ab.md). Manifest schema `manifest/2` is unchanged;
no guest bytes, card writes, serial devices or emulator boots are involved.

## 1. Scope

The canonical host tool `tools/wozix-sysupdate.py` can verify a manifest against
one public key (`--pubkey`) or against a **trust policy keyring** (`--keyring`).
The keyring gives the owner a deterministic, auditable way to:

- bootstrap a release key;
- keep historical releases verifiable after a key rotation (`retired`);
- stop trusting a compromised or withdrawn key (`revoked`);
- refuse new signatures from retired, revoked or unknown keys when signing
  with `--keyring`.

It applies equally to the `verify`/`pack`/`bcb-stage` commands and to the
`a2-ota-pack.py` wrapper, which passes the `keyring-*` commands through to the
canonical implementation. Embedding a keyring or revocation state into future
guest firmware is explicitly out of scope here and remains a guest task.

## 2. Threat model and trust anchor

The trust anchor is the keyring file itself (or, for simple single-key
workflows, the existing `--pubkey` argument). The owner distributes/bakes the
keyring deliberately; the tool never fetches keys over the network. A keyring
contains only public keys, never private key material.

- `key_id = sha256(Ed25519 SPKI DER)`, exactly matching the manifest signature
  field. The canonical Ed25519 SPKI DER is 44 bytes: the 12-byte
  `302a300506032b6570032100` prefix followed by the 32-byte public key.
- The manifest schema and signature body are unchanged: Ed25519 signs
  `canonical(manifest minus "signature")`.
- A keyring entry has one status:
  - `active`: trusted for verification and eligible to sign new releases with
    `pack --keyring`.
  - `retired`: trusted for verifying already-signed releases during a
    rotation, but not eligible to sign new releases with `pack --keyring`.
  - `revoked`: never trusted; verification fails before any signature or image
    check.
- A `key_id` absent from the keyring, malformed keyring fields, duplicate
  `key_id` values, invalid base64/DER or a `key_id`/DER hash mismatch all fail
  closed. Keyring validation is independent of manifest verification so a
  corrupt trust policy cannot accidentally downgrade to single-key checking.

## 3. Keyring schema `wozix-sysupdate/keyring/1`

Canonical JSON (sorted keys, compact separators, ASCII, closed schema) with one
trailing newline. The writer sorts `keys` by `key_id` for deterministic bytes.

```
schema  "wozix-sysupdate/keyring/1"   product "wozix"
keys    [ {key_id: 64-hex, pubkey: base64(44-byte Ed25519 SPKI DER),
           status: "active"|"retired"|"revoked"}, ... ]
```

`keys` must be a non-empty list; duplicate `key_id` entries are refused. No
private key is stored. Keyring JSON loaders reject duplicate object keys and
non-finite constants (A2-2398). `keyring-show` prints a compact status view
with keys sorted by `key_id`, which is suitable for release-audit output.

## 4. Lifecycle and CLI workflows

```sh
# Bootstrap a release key and trust policy
tools/wozix-sysupdate.py keygen --out-key release.pem --out-pub release.pub
tools/wozix-sysupdate.py keyring-init --pubkey release.pub --out keyring.json

# Sign only while the key is active in the trust policy
tools/wozix-sysupdate.py pack --image wozix.hdv --slot B --commit <40-hex> \
  --source-date-epoch N --rollback-index N --signing-key release.pem \
  --keyring keyring.json --out m.json
tools/wozix-sysupdate.py verify --manifest m.json --image wozix.hdv --slot B \
  --keyring keyring.json

# Planned rotation: new key becomes active, prior active keys become retired
tools/wozix-sysupdate.py keyring-rotate --keyring keyring.json --pubkey next.pub
# Historical manifests signed by retired keys still verify; old key cannot
# sign new releases through pack --keyring.

# Emergency withdrawal: key becomes revoked and is refused everywhere
tools/wozix-sysupdate.py keyring-revoke --keyring keyring.json --key-id <64-hex>

# Audit / explicit status administration
tools/wozix-sysupdate.py keyring-add --keyring keyring.json --pubkey other.pub \
  --status retired
tools/wozix-sysupdate.py keyring-show --keyring keyring.json
```

`keyring-rotate` refuses a public key already present in the keyring, retires
every currently `active` entry and adds the new key as `active`; `retired` and
`revoked` entries keep their status. `keyring-revoke` marks an existing
`key_id` revoked idempotently and fails on an unknown `key_id`. `bcb-stage`
accepts exactly one of `--pubkey` or `--keyring` and applies the same signature
and key-status rules before reading/staging the image, along with the BCB
active-slot and rollback checks.

Fail-closed CLI verify order with a keyring:
1. closed manifest schema check;
2. closed keyring schema validation;
3. manifest `signature.key_id` lookup and `revoked` refusal;
4. Ed25519 signature check using the keyring's DER public key;
5. slot binding, optional BCB active-slot/rollback rules;
6. image size, chunk digests and whole-image digest.

Exit codes remain 0 ok, 1 refused/verification failed, 2 usage (including
passing both or neither of `--pubkey`/`--keyring`).

## 5. Compatibility and guest implications

Single-key `--pubkey` behavior and all `manifest/2` bytes are unchanged. The
keyring is an optional host-side trust-policy layer; existing release
workflows continue to verify with a pinned public key. `pack --keyring` is an
opt-in guard for release automation so a retired/revoked key cannot silently
produce a new manifest. `a2-ota-pack.py` keeps its bundle contract unchanged
and forwards keyring commands; its `verify --bundle-dir` accepts `--keyring`
in place of `--pubkey`.

A future guest `sysupdate` implementation can embed the same public-key set
and status semantics (or a build-time subset), but guest-side keyring storage,
safe update of the anchor, and network revocation distribution are not
specified or implemented by this change.

## 6. Tests

`tools/test-wozix-sysupdate.py` covers keyring schema closure/validation,
canonical deterministic writing, active/retired/revoked verification,
unknown-key and malformed-keyring refusal, `pack --keyring` active-key gating,
rotation/revocation CLI lifecycle and `bcb-stage --keyring`. Existing
`scripts/test-wozix-sysupdate.sh`, `scripts/test-wozix-sysupdate-unit.sh` and
`tools/test-a2-ota-pack.py` gates continue to cover the unchanged manifest,
BCB and bundle contracts. All runs are HOST-only with temporary directories and
deterministic Ed25519 test keys.

## 7. Out of scope

Guest firmware keyring or secure boot, multi-signature thresholds, network
distribution of revocations, physical slot/BCB mapping, delta flashing, and
any card flashing or Unit 1 access.
