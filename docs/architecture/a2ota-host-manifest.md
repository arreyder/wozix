# a2ota — generic signed A/B OTA host artifact manifest (A2-2372)

`tools/a2ota.py` is a bounded **HOST-only** manifest generator and verifier
for arbitrary OTA payload files. It provides a small, deterministic manifest
with declarative slot binding, release version, payload byte length and
SHA-256, and either **Ed25519** or **HMAC-SHA256** signature verification.

## Relationship to the existing Drive-4 OTA tools

Trunk already has the canonical full-volume Drive-4 A/B OTA tools:

- `tools/wozix-sysupdate.py` — canonical signed A/B `wozix-sysupdate/manifest/2`
  packer/verifier (16 MiB volume, 256 × 64 KiB chunk digests, Ed25519,
  rollback index, keyring rotation/revocation and 512-byte BCB lifecycle);
- `tools/wozix-update.py` — manifest/1 single-image release manifest and a
  front door to manifest/2;
- `tools/a2-ota-pack.py` — bundle layout wrapper over manifest/2;
- `tools/wozix-ota-bridge.py` — manifest/1 → slot-bound manifest/2 bridge;
- `tools/wozix-ota-fsm.py` / `tools/wozix-ota-vectors.py` — guest-design FSM
  and golden vectors.

For real Drive-4 16 MiB card updates, those tools and their BCB/anti-rollback
contract remain authoritative. `a2ota.py` does **not** replace them, does not
write BCBs or update rollback floors, and uses a separate closed schema
(`a2ota/manifest/1`) so neither verifier accepts the other's manifests.
`a2ota.py` is useful when a bounded host-side manifest is needed for an
arbitrary-size artifact (for example a staged host payload, diagnostic
bundle or HMAC-protected CI artifact) with a simple slot/version/SHA-256
envelope and no Drive-4 volume geometry requirement.

## Manifest schema (`a2ota/manifest/1`)

The manifest is canonical JSON: sorted keys, compact `,`/`:` separators,
ASCII only, one trailing newline on disk. The schema is closed at every
level; duplicate JSON keys and unknown keys are refused.

```json
{
  "schema": "a2ota/manifest/1",
  "slot": "B",
  "version": "1.2.3",
  "image": {
    "name": "payload.bin",
    "byte_length": 4099,
    "sha256": "<64 lowercase hex>"
  },
  "signature": {
    "alg": "ed25519",
    "key_id": "<64 lowercase hex>",
    "value": "<base64>"
  }
}
```

| Field | Rule |
|---|---|
| `schema` | exactly `a2ota/manifest/1` |
| `slot` | exactly `A` or `B` (declarative target slot; verified against `--slot`) |
| `version` | 1..64 ASCII chars `[A-Za-z0-9._+-]`, starting alphanumeric |
| `image.name` | plain printable ASCII basename (1..255 chars, no `/`, `\` or controls) |
| `image.byte_length` | JSON integer (not bool), 0..1 GiB (`MAX_IMAGE_BYTES = 1 << 30`) |
| `image.sha256` | SHA-256 of the exact payload bytes, 64 lowercase hex |
| `signature.alg` | `ed25519` or `hmac-sha256` |
| `signature.key_id` | 64 lowercase hex; see signature schemes below |
| `signature.value` | canonical base64 signature: 64 bytes for Ed25519, 32 bytes for HMAC-SHA256 |

The manifest file itself is bounded to 64 KiB; images are streamed in 1 MiB
chunks and bounded to 1 GiB. Verification never allocates an image-sized
buffer and rejects non-regular files (directories, devices, FIFOs).

## Signature schemes

The signature covers `canonical(manifest without "signature")` — the exact
sorted compact ASCII JSON bytes of the unsigned body.

- **Ed25519:** signing and verification delegate to the canonical
  `tools/wozix-sysupdate.py` openssl backend (`pkeyutl -rawin`). The private
  key file is passed to `openssl pkey -pubout -outform DER` to validate that
  it is Ed25519 and derive the 44-byte SPKI DER; `key_id` is
  `sha256(SPKI DER)`. Verification derives the same `key_id` from
  `--ed25519-public-key` and checks it before signature verification.
  Ed25519 is deterministic, so identical inputs and key produce byte-identical
  manifests. Requires `openssl`; failures (missing tool, bad key, wrong key,
  bad signature) fail closed.
- **HMAC-SHA256:** Python stdlib `hmac` over the exact bytes of a raw key
  file (16..4096 bytes; no newline stripping). `key_id` is `sha256(key
  bytes)`. Signatures are 32 bytes and verified with `hmac.compare_digest`.
  HMAC is symmetric shared-secret verification for host/CI/development use;
  it does not provide asymmetric release provenance like Ed25519. Use a
  random key of at least 32 bytes and keep it out of the manifest/repository.
  The HMAC path has no `openssl` dependency.

Signature `value` must use canonical base64 (padding included); alternate
encodings are refused.

## CLI

```
a2ota.py create --image PATH --slot A|B --version VERSION \
                (--ed25519-private-key KEY | --hmac-key-file KEYFILE) \
                [--image-name NAME] [--out MANIFEST]
a2ota.py verify --manifest MANIFEST --image PATH --slot A|B \
                (--ed25519-public-key PUB | --hmac-key-file KEYFILE) \
                [--json]
```

- `create` hashes the image, builds the closed manifest body, signs it, and
  writes the canonical manifest atomically (temp file + fsync + `os.replace`)
  to `--out`, or to stdout when `--out` is omitted. Default
  `image.name` is the basename of `--image`; `--image-name` overrides it.
  It prints nothing on success when writing a file.
- `verify` loads the manifest strictly (size bound, UTF-8, duplicate-key and
  non-finite-constant rejection, closed schema), validates the trusted key
  and algorithm match (`--ed25519-public-key` only accepts `ed25519`;
  `--hmac-key-file` only accepts `hmac-sha256`), checks `key_id`, verifies
  the signature, enforces that `manifest.slot` equals `--slot`, then checks
  the image is a regular file of exactly `byte_length` and matching SHA-256,
  streaming the hash. On success it prints a one-line `a2ota: OK ...` summary,
  or one canonical `a2ota/result/1` JSON object with `--json`.
- Exit codes: `0` ok, `1` refused / verification failed, `2` usage error.
  With `--json`, failures emit `{"error","error_type"}` to stderr and **no**
  stdout. With `--json` any failure after parsing returns exit 1 (except
  argparse usage errors, which exit 2).

Typical use:

```sh
# HMAC-SHA256 CI/staging artifact
head -c 32 /dev/urandom > /secure/path/ota.key
python3 -I -B tools/a2ota.py create --image payload.bin --slot B \
    --version 1.2.3 --hmac-key-file /secure/path/ota.key --out manifest.json
python3 -I -B tools/a2ota.py verify --manifest manifest.json \
    --image payload.bin --slot B --hmac-key-file /secure/path/ota.key --json

# Ed25519 release verification
python3 -I -B tools/a2ota.py create --image payload.bin --slot A \
    --version 1.2.3 --ed25519-private-key release.pem --out manifest.json
python3 -I -B tools/a2ota.py verify --manifest manifest.json \
    --image payload.bin --slot A --ed25519-public-key release.pub
```

## Verify order and failure modes

Fail-closed order: manifest read/size/JSON/schema → trusted key file and
algorithm/key_id match → signature → `slot` equals `--slot` → image
regular-file and byte-length check → streaming SHA-256 check.

Refused cases include: tampered signed body (version, slot, length, hash,
name, algorithm, key_id or signature), duplicate/unknown/missing keys,
malformed/oversized/non-UTF-8 manifests, missing or mismatched key files,
wrong key or algorithm confusion, wrong requested slot, missing image,
non-regular image, truncated/oversized image, same-size bit flips and
images changed while reading.

## Tests and scope

`tools/test-a2ota.py` is a pure-HOST unittest suite (Ed25519 cases skip only
if `openssl` is unavailable; HMAC cases never require it) covering:
deterministic canonical output for HMAC and Ed25519; schema exactness and
bounds; `--json` success/refusal contract; tampered manifest fields and
signature; duplicate/malformed/non-finite/oversized manifests; missing,
directory, truncated, appended and bit-flipped images; wrong slots/keys/
algorithms; key-length limits; create input rejection and atomic output;
and usage exit codes. A2-2484 additionally guards `create --out` against
overwriting the source image or signing/HMAC key and verifies atomic
symlink-safe output (replacing the output symlink without touching its
target, with no temp-file residue). It is wired into
`scripts/test-trunk-ci.sh --host-only` and `scripts/test-host-scripts.sh`.

0 guest/kernel/SDK/firmware bytes; no card flashing, serial device, MAME,
Docker or network access; canonical `wozix` is never modified.

## Out of scope

- Replacing or altering canonical `wozix-sysupdate/manifest/2`,
  `wozix-update/manifest/1`, manifest/1→manifest/2 bridge or BCB lifecycle.
- Rollback indices, anti-rollback enforcement, keyring rotation/revocation,
  chunked/resumable delta flashing, or Drive-4 16 MiB geometry.
- Guest `sysupdate` code, physical slot/unit mapping, hardware writes, card
  flashing, or secure-boot claims. Ed25519 key custody/distribution and HMAC
  shared-secret distribution remain operational responsibilities.
