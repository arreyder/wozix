#!/usr/bin/env python3
"""wozix-update -- signed release and signed A/B OTA manifests for Drive-4 (A2-2021/A2-2241).

Everything that can be proven on the HOST before a single byte is written
to a card.  The guest-side writer (``sysupdate``) is out of scope; this
tool defines and enforces the host contracts it will consume.

    wozix-update.py pack   --image wozix.hdv --commit <40-hex> \
                           --source-date-epoch 1766000000 \
                           [--version 1.0.0] [--signing-key release.pem] \
                           [--out wozix.manifest.json] [--json]
    wozix-update.py pack   --image wozix.hdv --commit <40-hex> \
                           --source-date-epoch N --slot B --rollback-index 3 \
                           --signing-key release.pem [--keyring kr.json] [--out slot.json] [--json]
    wozix-update.py verify --manifest wozix.manifest.json --image wozix.hdv \
                           [--pubkey release.pub] [--allow-unsigned] [--json]
    wozix-update.py verify --manifest slot.json --image wozix.hdv --slot B \
                           (--pubkey release.pub | --keyring kr.json) [--bcb bcb.bin] [--json]
    wozix-update.py diff   --old old.json --new new.json \
                           [--old-image old.hdv --new-image new.hdv] [--json]

``--json`` on pack/verify emits one compact canonical ``wozix-update/result/1``
object on success.  ``pack --json`` requires ``--out`` so the manifest file
and the JSON result do not collide on stdout.

Safety invariants (see docs/architecture/wozix-update-ota.md):
  * the update target is Drive-4 (SmartPort ``unit: 4``) only; ``unit: 1``
    is the A2BENCH boot volume and is refused hard, in both directions;
  * the card image must be exactly 16,777,216 bytes (16 MiB);
  * the whole-image SHA-256 plus a per-64-KiB chunk SHA-256 list make a
    delta/resumable flash verifiable after every chunk;
  * a signed manifest is verified with Ed25519 (``openssl pkeyutl``);
    verify is fail-closed on a bit flip, a truncated image, a wrong key,
    a missing chunk, or ``unit: 1``;
  * signed A/B manifest/2 support (``--slot``/``--rollback-index``/
    ``--keyring``/``--bcb``) delegates signing, schema checks and
    verification to the canonical ``wozix-sysupdate.py``; manifest/1
    remains unchanged and has no slot/rollback binding.
  * A2-2484: manifest reads are bounded; signature values must be
    canonical base64; ``pack`` refuses to overwrite its image/key/keyring
    with ``--out`` and replaces outputs atomically without following a
    symlink; ``diff`` verifies supplied images against both manifests.

Exit: 0 ok, 1 refused or verification failed, 2 usage.
"""
import argparse
import base64
import binascii
import hashlib
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile

SCHEMA = "wozix-update/manifest/1"
RESULT_SCHEMA = "wozix-update/result/1"
PRODUCT = "wozix"
TARGET_UNIT = 4
TARGET_DEVICE = "drive4"
IMAGE_SIZE = 16_777_216
CHUNK_SIZE = 65_536
BLOCK_SIZE = 512
FULL_BLOCKS = IMAGE_SIZE // BLOCK_SIZE  # 32,768 blocks at 512 B
SHA256_RE = re.compile(r"\A[0-9a-f]{64}\Z")
COMMIT_RE = re.compile(r"\A[0-9a-f]{40}\Z")
MAX_MANIFEST_BYTES = 1 << 20
TOP_KEYS = {"schema", "product", "release", "target", "image", "chunk_size", "chunks", "signature"}
RELEASE_KEYS = {"commit", "source_date_epoch", "version"}
TARGET_KEYS = {"unit", "device"}
IMAGE_KEYS = {"name", "size", "sha256"}
CHUNK_KEYS = {"index", "offset", "size", "sha256"}
SIG_KEYS = {"alg", "key_id", "value"}
AB_SCHEMA = "wozix-sysupdate/manifest/2"
SLOTS = ("A", "B")
SYSUPDATE_TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "wozix-sysupdate.py")


class Fail(Exception):
    """A refusal or a verification failure: exit 1."""


# --- canonical JSON --------------------------------------------------------

def canonical(obj):
    """Deterministic bytes for signing and for the manifest file."""
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("ascii")


def _same_path(a, b):
    if not a or not b:
        return False
    try:
        if os.path.exists(a) and os.path.exists(b) and os.path.samefile(a, b):
            return True
    except OSError:
        pass
    return os.path.realpath(os.path.abspath(a)) == os.path.realpath(os.path.abspath(b))


def _atomic_write_bytes(path, data, mode=0o644):
    """Atomically replace *path* without following an output symlink."""
    directory = os.path.dirname(os.path.abspath(path)) or "."
    base = os.path.basename(path) or "output"
    tmp = None
    try:
        fd, tmp = tempfile.mkstemp(prefix="." + base + ".", suffix=".tmp",
                                   dir=directory)
        try:
            os.fchmod(fd, mode)
        except OSError:
            os.close(fd)
            raise
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
            fh.flush()
            os.fsync(fh.fileno())
        os.replace(tmp, path)
        tmp = None
        dfd = os.open(directory, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0))
        try:
            os.fsync(dfd)
        finally:
            os.close(dfd)
    finally:
        if tmp is not None:
            try:
                os.unlink(tmp)
            except OSError:
                pass


def emit_error(exc, args):
    """Refusal diagnostics: --json emits {"error","error_type"} on stderr."""
    if getattr(args, "json", False):
        err = {"error": str(exc), "error_type": type(exc).__name__}
        print(canonical(err).decode("ascii"), file=sys.stderr)
    else:
        print("wozix-update: %s" % exc, file=sys.stderr)


def sign_payload(manifest):
    """The manifest minus its signature, canonicalized."""
    return canonical({k: v for k, v in manifest.items() if k != "signature"})


def _json_no_duplicates(pairs):
    out = {}
    for key, value in pairs:
        if key in out:
            raise ValueError("duplicate JSON key %r" % key)
        out[key] = value
    return out


def _json_reject_constant(name):
    raise ValueError("non-finite JSON constant %s" % name)


def _load_json_manifest(path):
    try:
        with open(path, "rb") as fh:
            raw = fh.read(MAX_MANIFEST_BYTES + 1)
        if len(raw) > MAX_MANIFEST_BYTES:
            raise ValueError("manifest exceeds %d bytes" % MAX_MANIFEST_BYTES)
        manifest = json.loads(raw, object_pairs_hook=_json_no_duplicates,
                              parse_constant=_json_reject_constant)
    except (OSError, ValueError, UnicodeDecodeError) as exc:
        raise Fail("cannot read manifest %s: %s" % (path, exc))
    _need(isinstance(manifest, dict), "manifest must be a JSON object")
    return manifest


def _sysupdate_module():
    """Load the canonical manifest/2 module without writing bytecode."""
    if not os.path.isfile(SYSUPDATE_TOOL):
        raise Fail("canonical manifest/2 tool not found: %s" % SYSUPDATE_TOOL)
    prev = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec = importlib.util.spec_from_file_location("_wozix_sysupdate_validator", SYSUPDATE_TOOL)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod
    except Exception as exc:
        raise Fail("cannot load canonical manifest/2 tool: %s" % exc)
    finally:
        sys.dont_write_bytecode = prev


def _run_sysupdate(args):
    """Delegate canonical manifest/2 crypto/schema work; return raw stdout bytes."""
    if not os.path.isfile(SYSUPDATE_TOOL):
        raise Fail("canonical manifest/2 tool not found: %s" % SYSUPDATE_TOOL)
    env = dict(os.environ)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    try:
        proc = subprocess.run([sys.executable, "-B", SYSUPDATE_TOOL] + list(args),
                              capture_output=True, env=env)
    except OSError as exc:
        raise Fail("cannot run canonical manifest/2 tool: %s" % exc)
    if proc.returncode != 0:
        detail = (proc.stderr.decode("utf-8", "replace").strip()
                  or proc.stdout.decode("utf-8", "replace").strip())
        try:
            err = json.loads(proc.stderr.decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            err = None
        if isinstance(err, dict) and isinstance(err.get("error"), str):
            detail = err["error"]
        if detail.startswith("FAIL: "):
            detail = detail[6:]
        raise Fail(detail or "manifest/2 tool refused (rc=%d)" % proc.returncode)
    return proc.stdout


def manifest_chunks(manifest):
    """Validate manifest/1 or manifest/2 and return (chunk_size, image_size, hashes)."""
    _need(isinstance(manifest, dict), "manifest must be a JSON object")
    if manifest.get("schema") == AB_SCHEMA:
        su = _sysupdate_module()
        try:
            su.validate_schema(manifest)
        except su.Fail as exc:
            raise Fail(str(exc))
        return manifest["chunk_size"], manifest["image"]["size"], list(manifest["chunks"])
    validate_manifest(manifest)
    return (manifest["chunk_size"], manifest["image"]["size"],
            [c["sha256"] for c in manifest["chunks"]])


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


def _openssl_detail(proc):
    return (proc.stderr.decode("utf-8", "replace").strip()
            or "openssl rc=%d" % proc.returncode)


def openssl_sign(key_path, payload):
    exe = _openssl()
    with tempfile.TemporaryDirectory(prefix="wozix-update-sign.") as tmp:
        inp, outp = os.path.join(tmp, "in"), os.path.join(tmp, "sig")
        with open(inp, "wb") as fh:
            fh.write(payload)
        proc = subprocess.run([exe, "pkeyutl", "-sign", "-rawin", "-inkey", key_path,
                               "-in", inp, "-out", outp], capture_output=True)
        if proc.returncode:
            raise Fail("signing failed with %s: %s" % (key_path, _openssl_detail(proc)))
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
    proc = subprocess.run([exe, "pkey", "-pubin", "-in", pub_path, "-outform", "DER"],
                          capture_output=True)
    if proc.returncode:
        raise Fail("bad public key %s: %s" % (pub_path, _openssl_detail(proc)))
    return hashlib.sha256(proc.stdout).hexdigest()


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

    def is_int(value):
        return isinstance(value, int) and not isinstance(value, bool)

    _check_keys(m["release"], RELEASE_KEYS, "release")
    _need(isinstance(m["release"]["commit"], str) and COMMIT_RE.match(m["release"]["commit"]),
          "release.commit must be a full 40-hex git SHA")
    _need(is_int(m["release"]["source_date_epoch"]) and m["release"]["source_date_epoch"] >= 0,
          "release.source_date_epoch must be a non-negative integer")
    if "version" in m["release"]:
        _need(isinstance(m["release"]["version"], str) and m["release"]["version"],
              "release.version must be a non-empty string")

    _check_keys(m["target"], TARGET_KEYS, "target")
    unit = m["target"]["unit"]
    _need(is_int(unit), "target.unit must be %d (Drive 4), got %r" % (TARGET_UNIT, unit))
    if unit == 1:
        raise Fail("refusing update target unit 1 (A2BENCH boot volume)")
    _need(unit == TARGET_UNIT, "target.unit must be %d (Drive 4), got %r" % (TARGET_UNIT, unit))
    _need(m["target"]["device"] == TARGET_DEVICE,
          "target.device must be %r, got %r" % (TARGET_DEVICE, m["target"]["device"]))

    _check_keys(m["image"], IMAGE_KEYS, "image")
    _need(isinstance(m["image"]["name"], str) and m["image"]["name"], "image.name must be a non-empty string")
    _need(is_int(m["image"]["size"]) and m["image"]["size"] == IMAGE_SIZE,
          "image.size must be %d, got %r" % (IMAGE_SIZE, m["image"]["size"]))
    _need(isinstance(m["image"]["sha256"], str) and SHA256_RE.match(m["image"]["sha256"]),
          "image.sha256 must be 64 lowercase hex")

    _need(is_int(m["chunk_size"]) and m["chunk_size"] == CHUNK_SIZE,
          "chunk_size must be %d, got %r" % (CHUNK_SIZE, m["chunk_size"]))
    chunks = m["chunks"]
    want = (IMAGE_SIZE + CHUNK_SIZE - 1) // CHUNK_SIZE
    _need(isinstance(chunks, list) and len(chunks) == want,
          "chunks must hold exactly %d entries, got %r" % (want, len(chunks) if isinstance(chunks, list) else chunks))
    for i, c in enumerate(chunks):
        _check_keys(c, CHUNK_KEYS, "chunks[%d]" % i)
        _need(is_int(c["index"]) and c["index"] == i,
              "chunks[%d].index is %r (gap or reorder)" % (i, c["index"]))
        _need(is_int(c["offset"]) and c["offset"] == i * CHUNK_SIZE,
              "chunks[%d].offset is %r" % (i, c["offset"]))
        _need(is_int(c["size"]) and c["size"] == min(CHUNK_SIZE, IMAGE_SIZE - i * CHUNK_SIZE),
              "chunks[%d].size is %r" % (i, c["size"]))
        _need(isinstance(c["sha256"], str) and SHA256_RE.match(c["sha256"]),
              "chunks[%d].sha256 must be 64 lowercase hex" % i)

    if "signature" in m:
        _check_keys(m["signature"], SIG_KEYS, "signature")
        _need(m["signature"]["alg"] == "ed25519", "signature.alg must be 'ed25519'")
        _need(isinstance(m["signature"]["key_id"], str)
              and SHA256_RE.match(m["signature"]["key_id"]),
              "signature.key_id must be 64 lowercase hex")
        _need(isinstance(m["signature"]["value"], str),
              "signature.value must be base64 Ed25519 signature")
        try:
            raw_sig = base64.b64decode(m["signature"]["value"], validate=True)
        except (ValueError, binascii.Error):
            raise Fail("signature.value is not valid base64")
        _need(len(raw_sig) == 64, "signature.value must decode to 64 bytes")
        _need(base64.b64encode(raw_sig).decode("ascii") == m["signature"]["value"],
              "signature.value must be canonical base64")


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
        env_epoch = os.environ.get("SOURCE_DATE_EPOCH")
        if env_epoch is None:
            raise Fail("--source-date-epoch (or $SOURCE_DATE_EPOCH) is required")
        try:
            epoch = int(env_epoch)
        except ValueError:
            raise Fail("SOURCE_DATE_EPOCH must be an integer")
    if epoch < 0:
        raise Fail("--source-date-epoch must be non-negative")
    if args.version is not None and (not isinstance(args.version, str) or not args.version):
        raise Fail("--version must be a non-empty string")
    if args.out is not None and not args.out:
        raise Fail("--out must be a non-empty path")
    if not os.path.isfile(args.image):
        raise Fail("no such image: %s" % args.image)
    size = os.path.getsize(args.image)
    if size != IMAGE_SIZE:
        raise Fail("image must be exactly %d bytes, got %d" % (IMAGE_SIZE, size))
    if args.out is not None:
        for label, path in (("image", args.image), ("signing key", args.signing_key),
                            ("keyring", args.keyring)):
            if _same_path(args.out, path):
                raise Fail("refusing to overwrite input %s with --out: %s" % (label, path))

    ab_flags = args.slot is not None or args.rollback_index is not None or args.keyring is not None
    if ab_flags:
        if args.slot is None or args.rollback_index is None:
            raise Fail("--slot and --rollback-index are both required for a signed A/B manifest/2")
        if args.slot not in SLOTS:
            raise Fail("--slot must be A or B for a signed A/B manifest/2, got %r" % (args.slot,))
        if isinstance(args.rollback_index, bool) or not 0 <= args.rollback_index < 2**32:
            raise Fail("--rollback-index must be a u32 for a signed A/B manifest/2")
        if epoch >= 2**32:
            raise Fail("--source-date-epoch must be a u32 for a signed A/B manifest/2")
        if not args.signing_key:
            raise Fail("signed A/B manifest/2 pack requires --signing-key")
        if args.keyring is not None and not args.keyring:
            raise Fail("--keyring must be a non-empty path")
        if not os.path.isfile(args.signing_key):
            raise Fail("no such signing key: %s" % args.signing_key)
        cmd = ["pack", "--image", args.image, "--slot", args.slot,
               "--commit", args.commit, "--source-date-epoch", str(epoch),
               "--rollback-index", str(args.rollback_index),
               "--signing-key", args.signing_key]
        if args.version:
            cmd += ["--version", args.version]
        if args.keyring is not None:
            cmd += ["--keyring", args.keyring]
        if args.out is not None:
            cmd += ["--out", args.out]
        if args.json:
            cmd += ["--json"]
        out = _run_sysupdate(cmd)
        if args.json:
            res = json.loads(out.decode("ascii"))
            print(canonical({"schema": RESULT_SCHEMA, "command": "pack", "ok": True,
                             "manifest_schema": res["manifest_schema"],
                             "out": args.out,
                             "manifest_sha256": res["manifest_sha256"],
                             "slot": res["slot"],
                             "rollback_index": res["rollback_index"],
                             "commit": res["commit"],
                             "image_sha256": res["image_sha256"],
                             "key_id": res["key_id"],
                             "source_date_epoch": epoch,
                             "version": args.version or None}).decode("ascii"))
        elif args.out is None:
            sys.stdout.buffer.write(out)
        return 0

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
    if args.signing_key is not None:
        if not args.signing_key:
            raise Fail("--signing-key must be a non-empty path")
        if not os.path.isfile(args.signing_key):
            raise Fail("no such signing key: %s" % args.signing_key)
        sig = openssl_sign(args.signing_key, sign_payload(manifest))
        with tempfile.TemporaryDirectory(prefix="wozix-update-pub.") as tmp:
            pub = os.path.join(tmp, "pub.pem")
            proc = subprocess.run([_openssl(), "pkey", "-in", args.signing_key, "-pubout", "-out", pub],
                                  capture_output=True)
            if proc.returncode:
                raise Fail("bad signing key %s: %s" % (args.signing_key, _openssl_detail(proc)))
            key_id = key_id_of(pub)
        manifest["signature"] = {"alg": "ed25519", "key_id": key_id,
                                 "value": base64.b64encode(sig).decode("ascii")}

    blob = canonical(manifest) + b"\n"
    if args.out is not None:
        _atomic_write_bytes(args.out, blob)
    else:
        sys.stdout.buffer.write(blob)
    if args.json:
        print(canonical({"schema": RESULT_SCHEMA, "command": "pack", "ok": True,
                         "manifest_schema": SCHEMA, "out": args.out,
                         "manifest_sha256": hashlib.sha256(blob).hexdigest(),
                         "slot": None, "rollback_index": None,
                         "commit": args.commit,
                         "image_sha256": manifest["image"]["sha256"],
                         "key_id": manifest.get("signature", {}).get("key_id"),
                         "signed": "signature" in manifest,
                         "source_date_epoch": epoch,
                         "version": args.version or None}).decode("ascii"))
    return 0


def cmd_verify(args):
    manifest = _load_json_manifest(args.manifest)
    if manifest.get("schema") == AB_SCHEMA:
        if args.allow_unsigned:
            raise Fail("signed A/B manifest/2 requires a signature; --allow-unsigned is not supported")
        if args.slot not in SLOTS:
            raise Fail("manifest/2 verify requires --slot A or B")
        if (args.pubkey is not None) == (args.keyring is not None):
            raise Fail("manifest/2 verify requires exactly one of --pubkey or --keyring")
        cmd = ["verify", "--manifest", args.manifest, "--image", args.image,
               "--slot", args.slot]
        if args.pubkey is not None:
            cmd += ["--pubkey", args.pubkey]
        if args.keyring is not None:
            cmd += ["--keyring", args.keyring]
        if args.bcb is not None:
            cmd += ["--bcb", args.bcb]
        if args.json:
            cmd += ["--json"]
        out = _run_sysupdate(cmd).decode("utf-8", "replace").strip()
        if args.json:
            res = json.loads(out)
            print(canonical({"schema": RESULT_SCHEMA, "command": "verify", "ok": True,
                             "manifest_schema": res["manifest_schema"],
                             "slot": res["slot"],
                             "rollback_index": res["rollback_index"],
                             "image_sha256": res["sha256"],
                             "key_id": res["key_id"], "signed": True,
                             "bcb_view": res.get("bcb_view")}).decode("ascii"))
            return 0
        if out.startswith("OK "):
            out = out[3:]
        print("verify: OK  ab %s" % out)
        return 0

    validate_manifest(manifest)
    if args.slot is not None or args.keyring is not None or args.bcb is not None:
        raise Fail("manifest/1 is not slot-bound; --slot/--keyring/--bcb require a signed A/B manifest/2")

    sig = manifest.get("signature")
    if sig:
        if args.pubkey is None:
            raise Fail("manifest is signed but no --pubkey was given (cannot establish trust)")
        if not os.path.isfile(args.pubkey):
            raise Fail("no such public key: %s" % args.pubkey)
        if key_id_of(args.pubkey) != sig["key_id"]:
            raise Fail("signature key_id does not match the supplied --pubkey")
        if not openssl_verify(args.pubkey, sign_payload(manifest), base64.b64decode(sig["value"])):
            raise Fail("Ed25519 signature verification failed (wrong key or tampered manifest)")
    else:
        if args.pubkey is not None:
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

    if args.json:
        print(canonical({"schema": RESULT_SCHEMA, "command": "verify", "ok": True,
                         "manifest_schema": SCHEMA, "slot": None,
                         "rollback_index": None, "image_sha256": got,
                         "key_id": sig["key_id"] if sig else None,
                         "signed": bool(sig), "unit": manifest["target"]["unit"],
                         "chunks": len(manifest["chunks"])}).decode("ascii"))
        return 0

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


def _verify_diff_image(manifest, path, tag, chunk_size, chunk_digests):
    if not os.path.isfile(path):
        raise Fail("no such image: %s" % path)
    if os.path.getsize(path) != manifest["image"]["size"]:
        raise Fail("%s image size differs from the manifest" % tag)
    if sha256_file(path) != manifest["image"]["sha256"]:
        raise Fail("%s image whole-image SHA-256 mismatch" % tag)
    image_size = manifest["image"]["size"]
    with open(path, "rb") as fh:
        for i, want in enumerate(chunk_digests):
            data = fh.read(chunk_size)
            expect = min(chunk_size, image_size - i * chunk_size)
            if len(data) != expect or hashlib.sha256(data).hexdigest() != want:
                raise Fail("%s image chunk %d SHA-256 mismatch" % (tag, i))


def cmd_diff(args):
    old = _load_json_manifest(args.old)
    new = _load_json_manifest(args.new)
    old_cs, old_size, old_chunks = manifest_chunks(old)
    new_cs, new_size, new_chunks = manifest_chunks(new)
    if old_cs != new_cs or old_size != new_size or len(old_chunks) != len(new_chunks):
        raise Fail("manifests describe different image geometry")

    changed = [i for i, (a, b) in enumerate(zip(old_chunks, new_chunks)) if a != b]
    result = {
        "chunk_size": new_cs,
        "total_chunks": len(new_chunks),
        "changed_chunks": len(changed),
        "changed_chunk_indices": changed,
        "full_blocks": FULL_BLOCKS,
        "block_size": BLOCK_SIZE,
    }
    if bool(args.old_image) != bool(args.new_image):
        raise Fail("--old-image and --new-image must be given together")
    if args.old_image:
        _verify_diff_image(old, args.old_image, "old", old_cs, old_chunks)
        _verify_diff_image(new, args.new_image, "new", new_cs, new_chunks)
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
    pk.add_argument("--slot", default=None, help="A or B: emit signed A/B manifest/2")
    pk.add_argument("--rollback-index", type=int, default=None,
                    help="anti-rollback index for signed A/B manifest/2")
    pk.add_argument("--keyring", default=None,
                    help="host keyring trust policy for signed A/B manifest/2")
    pk.add_argument("--json", action="store_true",
                    help="emit one canonical JSON result (requires --out)")
    pk.set_defaults(func=cmd_pack)

    vf = sub.add_parser("verify", help="fail-closed verification of manifest + image")
    vf.add_argument("--manifest", required=True)
    vf.add_argument("--image", required=True)
    vf.add_argument("--pubkey", default=None)
    vf.add_argument("--allow-unsigned", action="store_true")
    vf.add_argument("--slot", default=None, help="A or B: verify signed A/B manifest/2")
    vf.add_argument("--keyring", default=None,
                    help="host keyring trust policy for signed A/B manifest/2")
    vf.add_argument("--bcb", default=None,
                    help="BCB file for manifest/2 active-slot and rollback rules")
    vf.add_argument("--json", action="store_true",
                    help="emit one canonical JSON result")
    vf.set_defaults(func=cmd_verify)

    df = sub.add_parser("diff", help="changed 64-KiB chunks and (with images) 512-B blocks")
    df.add_argument("--old", required=True)
    df.add_argument("--new", required=True)
    df.add_argument("--old-image", default=None)
    df.add_argument("--new-image", default=None)
    df.add_argument("--json", action="store_true")
    df.set_defaults(func=cmd_diff)

    args = p.parse_args(argv)
    if args.cmd == "pack" and args.json and not args.out:
        p.error("pack --json requires --out (manifest to file, JSON result to stdout)")
    try:
        return args.func(args)
    except (Fail, OSError) as exc:
        emit_error(exc, args)
        return 1


if __name__ == "__main__":
    sys.exit(main())
