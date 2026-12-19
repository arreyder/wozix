#!/usr/bin/env python3
"""wozix-update -- signed release manifests for verified Drive-4 A/B OS updates (A2-2021).

Stage 1 of the wozix OTA path: everything that can be proven on the HOST
before a single byte is written to a card.  The guest-side writer
(``sysupdate``) is out of scope; this tool defines and enforces the
contract it will consume.

    wozix-update.py pack   --image wozix.hdv --commit <40-hex> \
                           --source-date-epoch 1766000000 \
                           [--version 1.0.0] [--signing-key release.pem] \
                           [--out wozix.manifest.json]
    wozix-update.py verify --manifest wozix.manifest.json --image wozix.hdv \
                           [--pubkey release.pub] [--allow-unsigned]
    wozix-update.py diff   --old old.json --new new.json \
                           [--old-image old.hdv --new-image new.hdv] [--json]

Safety invariants (see docs/architecture/wozix-update-ota.md):
  * the update target is Drive-4 (SmartPort ``unit: 4``) only; ``unit: 1``
    is the A2BENCH boot volume and is refused hard, in both directions;
  * the card image must be exactly 16,777,216 bytes (16 MiB);
  * the whole-image SHA-256 plus a per-64-KiB chunk SHA-256 list make a
    delta/resumable flash verifiable after every chunk;
  * a signed manifest is verified with Ed25519 (``openssl pkeyutl``);
    verify is fail-closed on a bit flip, a truncated image, a wrong key,
    a missing chunk, or ``unit: 1``.

Exit: 0 ok, 1 refused or verification failed, 2 usage.
"""
import argparse
import base64
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile

SCHEMA = "wozix-update/manifest/1"
PRODUCT = "wozix"
TARGET_UNIT = 4
TARGET_DEVICE = "drive4"
IMAGE_SIZE = 16_777_216
CHUNK_SIZE = 65_536
BLOCK_SIZE = 512
FULL_BLOCKS = IMAGE_SIZE // BLOCK_SIZE  # 32,768 blocks at 512 B
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
COMMIT_RE = re.compile(r"^[0-9a-f]{40}$")
TOP_KEYS = {"schema", "product", "release", "target", "image", "chunk_size", "chunks", "signature"}
RELEASE_KEYS = {"commit", "source_date_epoch", "version"}
TARGET_KEYS = {"unit", "device"}
IMAGE_KEYS = {"name", "size", "sha256"}
CHUNK_KEYS = {"index", "offset", "size", "sha256"}
SIG_KEYS = {"alg", "key_id", "value"}


class Fail(Exception):
    """A refusal or a verification failure: exit 1."""


# --- canonical JSON --------------------------------------------------------

def canonical(obj):
    """Deterministic bytes for signing and for the manifest file."""
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("ascii")


def sign_payload(manifest):
    """The manifest minus its signature, canonicalized."""
    return canonical({k: v for k, v in manifest.items() if k != "signature"})


# --- hashing ---------------------------------------------------------------

def sha256_file(path, chunk=1 << 20):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for blk in iter(lambda: fh.read(chunk), b""):
            h.update(blk)
    return h.hexdigest()


def chunk_hashes(path, size, chunk_size):
    out = []
    with open(path, "rb") as fh:
        index = 0
        while True:
            data = fh.read(chunk_size)
            if not data:
                break
            if len(data) != min(chunk_size, size - index * chunk_size):
                raise Fail("image is truncated inside chunk %d" % index)
            out.append({"index": index, "offset": index * chunk_size,
                        "size": len(data), "sha256": hashlib.sha256(data).hexdigest()})
            index += 1
    return out


# --- Ed25519 via openssl ---------------------------------------------------

def _openssl():
    exe = os.environ.get("OPENSSL", "openssl")
    try:
        subprocess.run([exe, "version"], check=True, capture_output=True)
    except (OSError, subprocess.CalledProcessError) as exc:
        raise Fail("openssl is required for Ed25519 (OPENSSL=%s): %s" % (exe, exc))
    return exe


def openssl_sign(key_path, payload):
    exe = _openssl()
    with tempfile.TemporaryDirectory(prefix="wozix-update-sign.") as tmp:
        inp, outp = os.path.join(tmp, "in"), os.path.join(tmp, "sig")
        with open(inp, "wb") as fh:
            fh.write(payload)
        subprocess.run([exe, "pkeyutl", "-sign", "-rawin", "-inkey", key_path,
                        "-in", inp, "-out", outp], check=True, capture_output=True)
        with open(outp, "rb") as fh:
            return fh.read()


def openssl_verify(pub_path, payload, signature):
    exe = _openssl()
    with tempfile.TemporaryDirectory(prefix="wozix-update-verify.") as tmp:
        inp, sig = os.path.join(tmp, "in"), os.path.join(tmp, "sig")
        with open(inp, "wb") as fh:
            fh.write(payload)
        with open(sig, "wb") as fh:
            fh.write(signature)
        proc = subprocess.run([exe, "pkeyutl", "-verify", "-rawin", "-pubin", "-inkey", pub_path,
                               "-in", inp, "-sigfile", sig], capture_output=True)
        return proc.returncode == 0


def key_id_of(pub_path):
    exe = _openssl()
    der = subprocess.run([exe, "pkey", "-pubin", "-in", pub_path, "-outform", "DER"],
                         check=True, capture_output=True).stdout
    return hashlib.sha256(der).hexdigest()


# --- schema ----------------------------------------------------------------

def _need(cond, msg):
    if not cond:
        raise Fail(msg)


def _check_keys(d, keys, where):
    _need(isinstance(d, dict), "%s must be an object" % where)
    extra = set(d) - keys
    missing = keys - set(d) - ({"version"} if where == "release" else set())
    _need(not extra, "%s has unknown key(s): %s" % (where, ", ".join(sorted(extra))))
    _need(not missing, "%s is missing key(s): %s" % (where, ", ".join(sorted(missing))))


def validate_manifest(m):
    _need(isinstance(m, dict), "manifest must be a JSON object")
    extra = set(m) - TOP_KEYS
    missing = TOP_KEYS - set(m) - {"signature"}
    _need(not extra, "manifest has unknown top-level key(s): %s" % ", ".join(sorted(extra)))
    _need(not missing, "manifest is missing top-level key(s): %s" % ", ".join(sorted(missing)))
    _need(m["schema"] == SCHEMA, "unsupported schema %r (want %r)" % (m["schema"], SCHEMA))
    _need(m["product"] == PRODUCT, "unsupported product %r (want %r)" % (m["product"], PRODUCT))

    _check_keys(m["release"], RELEASE_KEYS, "release")
    _need(COMMIT_RE.match(str(m["release"]["commit"])), "release.commit must be a full 40-hex git SHA")
    _need(isinstance(m["release"]["source_date_epoch"], int) and m["release"]["source_date_epoch"] >= 0,
          "release.source_date_epoch must be a non-negative integer")
    if "version" in m["release"]:
        _need(isinstance(m["release"]["version"], str) and m["release"]["version"],
              "release.version must be a non-empty string")

    _check_keys(m["target"], TARGET_KEYS, "target")
    unit = m["target"]["unit"]
    if unit == 1:
        raise Fail("refusing update target unit 1 (A2BENCH boot volume)")
    _need(unit == TARGET_UNIT, "target.unit must be %d (Drive 4), got %r" % (TARGET_UNIT, unit))
    _need(m["target"]["device"] == TARGET_DEVICE,
          "target.device must be %r, got %r" % (TARGET_DEVICE, m["target"]["device"]))

    _check_keys(m["image"], IMAGE_KEYS, "image")
    _need(isinstance(m["image"]["name"], str) and m["image"]["name"], "image.name must be a non-empty string")
    _need(m["image"]["size"] == IMAGE_SIZE,
          "image.size must be %d, got %r" % (IMAGE_SIZE, m["image"]["size"]))
    _need(SHA256_RE.match(str(m["image"]["sha256"])), "image.sha256 must be 64 lowercase hex")

    _need(m["chunk_size"] == CHUNK_SIZE, "chunk_size must be %d, got %r" % (CHUNK_SIZE, m["chunk_size"]))
    chunks = m["chunks"]
    want = (IMAGE_SIZE + CHUNK_SIZE - 1) // CHUNK_SIZE
    _need(isinstance(chunks, list) and len(chunks) == want,
          "chunks must hold exactly %d entries, got %r" % (want, len(chunks) if isinstance(chunks, list) else chunks))
    for i, c in enumerate(chunks):
        _check_keys(c, CHUNK_KEYS, "chunks[%d]" % i)
        _need(c["index"] == i, "chunks[%d].index is %r (gap or reorder)" % (i, c["index"]))
        _need(c["offset"] == i * CHUNK_SIZE, "chunks[%d].offset is %r" % (i, c["offset"]))
        _need(c["size"] == min(CHUNK_SIZE, IMAGE_SIZE - i * CHUNK_SIZE),
              "chunks[%d].size is %r" % (i, c["size"]))
        _need(SHA256_RE.match(str(c["sha256"])), "chunks[%d].sha256 must be 64 lowercase hex" % i)

    if "signature" in m:
        _check_keys(m["signature"], SIG_KEYS, "signature")
        _need(m["signature"]["alg"] == "ed25519", "signature.alg must be 'ed25519'")
        _need(SHA256_RE.match(str(m["signature"]["key_id"])), "signature.key_id must be 64 lowercase hex")
        try:
            base64.b64decode(m["signature"]["value"], validate=True)
        except Exception:
            raise Fail("signature.value is not valid base64")


# --- subcommands -----------------------------------------------------------

def cmd_pack(args):
    if args.unit == 1:
        raise Fail("refusing to build an update for unit 1 (A2BENCH boot volume)")
    if args.unit != TARGET_UNIT:
        raise Fail("only Drive 4 (unit %d) is a supported update target, got %r" % (TARGET_UNIT, args.unit))
    if not COMMIT_RE.match(args.commit or ""):
        raise Fail("--commit must be a full 40-hex git SHA")
    epoch = args.source_date_epoch
    if epoch is None:
        env = os.environ.get("SOURCE_DATE_EPOCH")
        if env is None:
            raise Fail("--source-date-epoch (or $SOURCE_DATE_EPOCH) is required")
        epoch = int(env)
    if epoch < 0:
        raise Fail("--source-date-epoch must be non-negative")
    if not os.path.isfile(args.image):
        raise Fail("no such image: %s" % args.image)
    size = os.path.getsize(args.image)
    if size != IMAGE_SIZE:
        raise Fail("image must be exactly %d bytes, got %d" % (IMAGE_SIZE, size))

    manifest = {
        "schema": SCHEMA,
        "product": PRODUCT,
        "release": {"commit": args.commit, "source_date_epoch": epoch},
        "target": {"unit": TARGET_UNIT, "device": TARGET_DEVICE},
        "image": {"name": os.path.basename(args.image), "size": size,
                  "sha256": sha256_file(args.image)},
        "chunk_size": CHUNK_SIZE,
        "chunks": chunk_hashes(args.image, size, CHUNK_SIZE),
    }
    if args.version:
        manifest["release"]["version"] = args.version
    if args.signing_key:
        if not os.path.isfile(args.signing_key):
            raise Fail("no such signing key: %s" % args.signing_key)
        sig = openssl_sign(args.signing_key, sign_payload(manifest))
        with tempfile.TemporaryDirectory(prefix="wozix-update-pub.") as tmp:
            pub = os.path.join(tmp, "pub.pem")
            subprocess.run([_openssl(), "pkey", "-in", args.signing_key, "-pubout", "-out", pub],
                           check=True, capture_output=True)
            key_id = key_id_of(pub)
        manifest["signature"] = {"alg": "ed25519", "key_id": key_id,
                                 "value": base64.b64encode(sig).decode("ascii")}

    blob = canonical(manifest) + b"\n"
    if args.out:
        with open(args.out, "wb") as fh:
            fh.write(blob)
    else:
        sys.stdout.buffer.write(blob)
    return 0


def cmd_verify(args):
    with open(args.manifest, "rb") as fh:
        manifest = json.load(fh)
    validate_manifest(manifest)

    sig = manifest.get("signature")
    if sig:
        if not args.pubkey:
            raise Fail("manifest is signed but no --pubkey was given (cannot establish trust)")
        if not os.path.isfile(args.pubkey):
            raise Fail("no such public key: %s" % args.pubkey)
        if key_id_of(args.pubkey) != sig["key_id"]:
            raise Fail("signature key_id does not match the supplied --pubkey")
        if not openssl_verify(args.pubkey, sign_payload(manifest), base64.b64decode(sig["value"])):
            raise Fail("Ed25519 signature verification failed (wrong key or tampered manifest)")
    else:
        if args.pubkey:
            raise Fail("--pubkey was given but the manifest is unsigned")
        if not args.allow_unsigned:
            raise Fail("manifest is unsigned (pass --allow-unsigned to verify integrity only)")

    if not os.path.isfile(args.image):
        raise Fail("no such image: %s" % args.image)
    size = os.path.getsize(args.image)
    if size != manifest["image"]["size"]:
        raise Fail("image is %d bytes, manifest says %d (truncated or wrong image)"
                   % (size, manifest["image"]["size"]))
    got = sha256_file(args.image)
    if got != manifest["image"]["sha256"]:
        raise Fail("whole-image SHA-256 mismatch (bit flip or wrong image)")
    for c in manifest["chunks"]:
        with open(args.image, "rb") as fh:
            fh.seek(c["offset"])
            data = fh.read(c["size"])
        if hashlib.sha256(data).hexdigest() != c["sha256"]:
            raise Fail("chunk %d SHA-256 mismatch" % c["index"])

    signed = "signed (ed25519 key_id %s)" % sig["key_id"] if sig else "UNSIGNED (integrity only)"
    print("verify: OK  unit=%d size=%d chunks=%d image=%s %s"
          % (manifest["target"]["unit"], manifest["image"]["size"], len(manifest["chunks"]), got, signed))
    return 0


def _changed_blocks(old_image, new_image):
    ranges, count, first = [], 0, None
    with open(old_image, "rb") as fo, open(new_image, "rb") as fn:
        index = 0
        while True:
            a, b = fo.read(BLOCK_SIZE), fn.read(BLOCK_SIZE)
            if not a or not b:
                break
            if a != b:
                count += 1
                if first is None:
                    first = index
                if ranges and ranges[-1][1] == index - 1:
                    ranges[-1][1] = index
                else:
                    ranges.append([index, index])
            index += 1
    return count, ranges, first


def cmd_diff(args):
    with open(args.old, "rb") as fh:
        old = json.load(fh)
    with open(args.new, "rb") as fh:
        new = json.load(fh)
    validate_manifest(old)
    validate_manifest(new)
    if old["chunk_size"] != new["chunk_size"] or old["image"]["size"] != new["image"]["size"]:
        raise Fail("manifests describe different image geometry")

    changed = [c["index"] for c, d in zip(old["chunks"], new["chunks"]) if c["sha256"] != d["sha256"]]
    result = {
        "chunk_size": new["chunk_size"],
        "total_chunks": len(new["chunks"]),
        "changed_chunks": len(changed),
        "changed_chunk_indices": changed,
        "full_blocks": FULL_BLOCKS,
        "block_size": BLOCK_SIZE,
    }
    if bool(args.old_image) != bool(args.new_image):
        raise Fail("--old-image and --new-image must be given together")
    if args.old_image:
        for path, tag in ((args.old_image, "old"), (args.new_image, "new")):
            if not os.path.isfile(path):
                raise Fail("no such image: %s" % path)
            if os.path.getsize(path) != new["image"]["size"]:
                raise Fail("%s image size differs from the manifest" % tag)
        count, ranges, first = _changed_blocks(args.old_image, args.new_image)
        result.update({"changed_blocks": count, "changed_block_ranges": ranges[:32],
                       "first_changed_block": first,
                       "delta_speedup": round(FULL_BLOCKS / count, 3) if count else None})
    if args.json:
        print(canonical(result).decode("ascii"))
    else:
        print("diff: %d/%d chunks changed (64 KiB each)" % (result["changed_chunks"], result["total_chunks"]))
        if changed:
            print("      chunk indices: %s" % ", ".join(str(i) for i in changed[:32])
                  + (" ..." if len(changed) > 32 else ""))
        if "changed_blocks" in result:
            print("      %d/%d blocks changed (512 B each); delta writes %s of a full %d-block flash"
                  % (result["changed_blocks"], FULL_BLOCKS,
                     ("%.1fx fewer" % result["delta_speedup"]) if result["delta_speedup"] else "0",
                     FULL_BLOCKS))
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(prog="wozix-update.py", description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd", required=True)

    pk = sub.add_parser("pack", help="build a deterministic signed release manifest")
    pk.add_argument("--image", required=True)
    pk.add_argument("--commit", required=True, help="exact 40-hex main commit")
    pk.add_argument("--source-date-epoch", type=int, default=None)
    pk.add_argument("--version", default=None)
    pk.add_argument("--unit", type=int, default=TARGET_UNIT)
    pk.add_argument("--signing-key", default=None)
    pk.add_argument("--out", default=None)
    pk.set_defaults(func=cmd_pack)

    vf = sub.add_parser("verify", help="fail-closed verification of manifest + image")
    vf.add_argument("--manifest", required=True)
    vf.add_argument("--image", required=True)
    vf.add_argument("--pubkey", default=None)
    vf.add_argument("--allow-unsigned", action="store_true")
    vf.set_defaults(func=cmd_verify)

    df = sub.add_parser("diff", help="changed 64-KiB chunks and (with images) 512-B blocks")
    df.add_argument("--old", required=True)
    df.add_argument("--new", required=True)
    df.add_argument("--old-image", default=None)
    df.add_argument("--new-image", default=None)
    df.add_argument("--json", action="store_true")
    df.set_defaults(func=cmd_diff)

    args = p.parse_args(argv)
    try:
        return args.func(args)
    except Fail as exc:
        print("wozix-update: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
