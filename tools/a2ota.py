#!/usr/bin/env python3
"""a2ota -- bounded HOST-only signed A/B OTA artifact manifest tool (A2-2372).

This is a small, generic host manifest helper for arbitrary-size OTA
payloads.  It complements -- and does not replace -- the canonical
Drive-4 16 MiB A/B sysupdate manifest/2 and BCB tooling in
``wozix-sysupdate.py`` (Ed25519, rollback index, keyring, BCB).  Use
``wozix-sysupdate.py``/``wozix-update.py`` for real full-volume Drive-4
card updates; use ``a2ota.py`` when a bounded, self-contained manifest
with a declarative slot and version, payload byte length and SHA-256,
and either Ed25519 or HMAC-SHA256 cover is needed on the HOST.

    a2ota.py create --image PATH --slot A|B --version VERSION \\
                    (--ed25519-private-key KEY | --hmac-key-file KEYFILE) \\
                    [--image-name NAME] [--out MANIFEST]
    a2ota.py verify --manifest MANIFEST --image PATH --slot A|B \\
                    (--ed25519-public-key PUB | --hmac-key-file KEYFILE) \\
                    [--json]

Manifest schema (``a2ota/manifest/1``), canonical JSON with sorted keys,
compact separators, ASCII, one trailing newline on disk:

    {
      "schema": "a2ota/manifest/1",
      "slot": "A"|"B",
      "version": "<1..64 ASCII [A-Za-z0-9._+-]>",
      "image": {"name": "<basename>", "byte_length": <int>,
                "sha256": "<64 lowercase hex>"},
      "signature": {"alg": "ed25519"|"hmac-sha256",
                    "key_id": "<64 lowercase hex>", "value": "<base64>"}
    }

Signatures cover the canonical manifest with ``signature`` removed.
Ed25519 uses the canonical ``wozix-sysupdate.py`` openssl backend;
``key_id`` is SHA-256 of the 44-byte Ed25519 SPKI DER public key.
HMAC-SHA256 uses Python's stdlib hmac over a raw key file (16..4096
bytes, exact bytes); ``key_id`` is SHA-256 of the key bytes.  HMAC is
symmetric and intended for host/CI shared-secret use; Ed25519 is
recommended for release verification.

Verify is fail-closed: strict closed-schema JSON (duplicate keys and
unknown keys refused), key/algorithm/key_id match, signature, requested
slot binding, image regular-file/byte-length/SHA-256.  Missing,
truncated, oversized or bit-flipped images fail.  Create refuses an
``--out`` path that aliases the image or key input and writes manifests
atomically (A2-2484).  No card, serial
device, emulator, Docker or network access.  Exit: 0 ok, 1 refused /
verification failed, 2 usage.
"""
import argparse
import base64
import binascii
import hashlib
import hmac
import importlib.util
import json
import os
import re
import stat
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SYSUPDATE_TOOL = os.path.join(HERE, "wozix-sysupdate.py")
SCHEMA = "a2ota/manifest/1"
RESULT_SCHEMA = "a2ota/result/1"
SLOTS = ("A", "B")
SIGNATURE_ALGS = ("ed25519", "hmac-sha256")
DEFAULT_HMAC_ALG = "hmac-sha256"

TOP_KEYS = {"schema", "slot", "version", "image", "signature"}
IMAGE_KEYS = {"name", "byte_length", "sha256"}
SIG_KEYS = {"alg", "key_id", "value"}

SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
VERSION_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]{0,63}$")

MAX_MANIFEST_BYTES = 64 * 1024
MAX_IMAGE_BYTES = 1 << 30          # 1 GiB safety bound for host hashing
MAX_IMAGE_NAME_LEN = 255
MAX_VERSION_LEN = 64
MIN_HMAC_KEY_BYTES = 16
MAX_HMAC_KEY_BYTES = 4096
SIG_LEN = {"ed25519": 64, "hmac-sha256": 32}
ED25519_SPKI_PREFIX = bytes.fromhex("302a300506032b6570032100")
ED25519_SPKI_LEN = len(ED25519_SPKI_PREFIX) + 32
HASH_CHUNK = 1 << 20
OPENSSL_TIMEOUT_S = 15

_SYSUPDATE_MODULE = None


class Fail(Exception):
    """A refusal or verification failure: exit 1."""


def need(cond, msg):
    if not cond:
        raise Fail(msg)


def canonical(obj):
    """Deterministic signing/file bytes: sorted compact ASCII JSON."""
    return json.dumps(obj, sort_keys=True, separators=(",", ":"),
                      ensure_ascii=True).encode("ascii")


def body(manifest):
    """The signed body: manifest without its signature member."""
    return canonical({k: v for k, v in manifest.items() if k != "signature"})


def check_slot(slot):
    need(isinstance(slot, str) and slot in SLOTS,
         "slot must be A or B, got %r" % (slot,))
    return slot


def check_version(version):
    need(isinstance(version, str) and VERSION_RE.fullmatch(version),
         "version must be 1..%d ASCII chars [A-Za-z0-9._+-] starting with "
         "an alphanumeric" % MAX_VERSION_LEN)
    return version


def check_image_name(name):
    need(isinstance(name, str) and 1 <= len(name) <= MAX_IMAGE_NAME_LEN,
         "image name must be 1..%d characters" % MAX_IMAGE_NAME_LEN)
    need(name.isascii() and name not in (".", "..") and
         all(0x20 <= ord(ch) <= 0x7e and ch not in "/\\" for ch in name),
         "image name must be a plain printable ASCII basename (no slash, "
         "backslash or control characters)")
    return name


def _sysupdate_module():
    """Load canonical wozix-sysupdate.py Ed25519 helpers without bytecode."""
    global _SYSUPDATE_MODULE
    if _SYSUPDATE_MODULE is not None:
        return _SYSUPDATE_MODULE
    if not os.path.isfile(SYSUPDATE_TOOL):
        raise Fail("canonical Ed25519 implementation not found: %s" % SYSUPDATE_TOOL)
    prev = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec = importlib.util.spec_from_file_location("_a2ota_sysupdate", SYSUPDATE_TOOL)
        if spec is None or spec.loader is None:
            raise Fail("cannot load canonical Ed25519 implementation: %s" % SYSUPDATE_TOOL)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
    except Fail:
        raise
    except Exception as exc:
        raise Fail("cannot load canonical Ed25519 implementation: %s" % exc)
    finally:
        sys.dont_write_bytecode = prev
    _SYSUPDATE_MODULE = mod
    return mod


def _ed25519_der(key_path, private):
    """Return the 44-byte Ed25519 SPKI DER for a private/public key file."""
    exe = os.environ.get("OPENSSL", "openssl")
    if private:
        args = ["pkey", "-in", key_path, "-pubout", "-outform", "DER"]
    else:
        args = ["pkey", "-pubin", "-in", key_path, "-outform", "DER"]
    try:
        proc = subprocess.run([exe] + args, capture_output=True,
                              timeout=OPENSSL_TIMEOUT_S)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise Fail("openssl is required for Ed25519 (OPENSSL=%s): %s" % (exe, exc))
    if proc.returncode != 0:
        detail = proc.stderr.decode("utf-8", "replace").strip() or "openssl failed"
        raise Fail("invalid Ed25519 %s key %s: %s"
                   % ("private" if private else "public", key_path, detail))
    der = proc.stdout
    if len(der) != ED25519_SPKI_LEN or not der.startswith(ED25519_SPKI_PREFIX):
        raise Fail("key %s is not an Ed25519 key" % key_path)
    return der


def _read_hmac_key(path):
    """Read a bounded raw HMAC key file; exact bytes, 16..4096 bytes."""
    try:
        st = os.stat(path)
    except OSError as exc:
        raise Fail("cannot stat HMAC key %s: %s" % (path, exc))
    need(stat.S_ISREG(st.st_mode), "HMAC key %s is not a regular file" % path)
    need(MIN_HMAC_KEY_BYTES <= st.st_size <= MAX_HMAC_KEY_BYTES,
         "HMAC key %s must be %d..%d bytes, got %d"
         % (path, MIN_HMAC_KEY_BYTES, MAX_HMAC_KEY_BYTES, st.st_size))
    try:
        with open(path, "rb") as fh:
            data = fh.read(MAX_HMAC_KEY_BYTES + 1)
    except OSError as exc:
        raise Fail("cannot read HMAC key %s: %s" % (path, exc))
    need(len(data) == st.st_size and MIN_HMAC_KEY_BYTES <= len(data) <= MAX_HMAC_KEY_BYTES,
         "HMAC key %s changed while reading or has invalid length" % path)
    return data


def _strict_pairs(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise Fail("manifest contains duplicate JSON key %r" % key)
        obj[key] = value
    return obj


def _reject_constant(token):
    raise Fail("manifest contains non-finite JSON constant %r" % token)


def load_manifest(path):
    """Strictly load a bounded JSON manifest object from *path*."""
    try:
        st = os.stat(path)
    except OSError as exc:
        raise Fail("cannot stat manifest %s: %s" % (path, exc))
    need(stat.S_ISREG(st.st_mode), "manifest %s is not a regular file" % path)
    need(st.st_size <= MAX_MANIFEST_BYTES,
         "manifest %s exceeds %d bytes" % (path, MAX_MANIFEST_BYTES))
    try:
        with open(path, "rb") as fh:
            raw = fh.read(MAX_MANIFEST_BYTES + 1)
    except OSError as exc:
        raise Fail("cannot read manifest %s: %s" % (path, exc))
    need(len(raw) <= MAX_MANIFEST_BYTES,
         "manifest %s exceeds %d bytes" % (path, MAX_MANIFEST_BYTES))
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise Fail("manifest %s is not valid UTF-8: %s" % (path, exc))
    try:
        obj = json.loads(text, object_pairs_hook=_strict_pairs,
                         parse_constant=_reject_constant)
    except Fail:
        raise
    except ValueError as exc:
        raise Fail("manifest %s is not valid JSON: %s" % (path, exc))
    need(isinstance(obj, dict), "manifest %s must be a JSON object" % path)
    return obj


def decode_signature(manifest):
    """Strictly decode signature.value to raw bytes for the declared alg."""
    sig = manifest["signature"]
    alg = sig["alg"]
    value = sig["value"]
    need(isinstance(value, str) and 1 <= len(value) <= 1024,
         "signature.value must be a bounded base64 string")
    try:
        raw = base64.b64decode(value, validate=True)
    except (binascii.Error, ValueError):
        raise Fail("signature.value is not valid base64")
    need(base64.b64encode(raw).decode("ascii") == value,
         "signature.value must use canonical base64 padding/encoding")
    need(len(raw) == SIG_LEN[alg],
         "signature.value for %s must decode to %d bytes, got %d"
         % (alg, SIG_LEN[alg], len(raw)))
    return raw


def validate_manifest(m):
    """Closed-schema validation of a2ota/manifest/1 (no I/O, no crypto)."""
    need(isinstance(m, dict), "manifest must be a JSON object")
    need(set(m) == TOP_KEYS,
         "manifest keys must be exactly %s, got %s"
         % (sorted(TOP_KEYS), sorted(m)))
    need(m["schema"] == SCHEMA,
         "manifest schema must be %r, got %r" % (SCHEMA, m["schema"]))
    check_slot(m["slot"])
    check_version(m["version"])

    image = m["image"]
    need(isinstance(image, dict), "image must be an object")
    need(set(image) == IMAGE_KEYS,
         "image keys must be exactly %s, got %s"
         % (sorted(IMAGE_KEYS), sorted(image)))
    check_image_name(image["name"])
    byte_length = image["byte_length"]
    need(type(byte_length) is int and 0 <= byte_length <= MAX_IMAGE_BYTES,
         "image.byte_length must be an integer 0..%d (got %r)"
         % (MAX_IMAGE_BYTES, byte_length))
    need(isinstance(image["sha256"], str) and SHA256_RE.fullmatch(image["sha256"]),
         "image.sha256 must be 64 lowercase hex characters")

    sig = m["signature"]
    need(isinstance(sig, dict), "signature must be an object")
    need(set(sig) == SIG_KEYS,
         "signature keys must be exactly %s, got %s"
         % (sorted(SIG_KEYS), sorted(sig)))
    need(sig["alg"] in SIGNATURE_ALGS,
         "signature.alg must be one of %s, got %r"
         % (list(SIGNATURE_ALGS), sig["alg"]))
    need(isinstance(sig["key_id"], str) and SHA256_RE.fullmatch(sig["key_id"]),
         "signature.key_id must be 64 lowercase hex characters")
    decode_signature(m)


def _inspect_image(path):
    """Return (byte_length, sha256) for a regular image file; fail closed."""
    try:
        st = os.stat(path)
    except OSError as exc:
        raise Fail("cannot stat image %s: %s" % (path, exc))
    need(stat.S_ISREG(st.st_mode), "image %s is not a regular file" % path)
    need(st.st_size <= MAX_IMAGE_BYTES,
         "image %s is %d bytes, maximum is %d" % (path, st.st_size, MAX_IMAGE_BYTES))
    digest = hashlib.sha256()
    total = 0
    try:
        with open(path, "rb") as fh:
            st2 = os.fstat(fh.fileno())
            need(stat.S_ISREG(st2.st_mode) and st2.st_size == st.st_size,
                 "image %s changed while opening" % path)
            while True:
                chunk = fh.read(HASH_CHUNK)
                if not chunk:
                    break
                total += len(chunk)
                need(total <= MAX_IMAGE_BYTES,
                     "image %s grew beyond maximum %d bytes" % (path, MAX_IMAGE_BYTES))
                digest.update(chunk)
    except OSError as exc:
        raise Fail("cannot read image %s: %s" % (path, exc))
    need(total == st.st_size, "image %s changed while reading" % path)
    return total, digest.hexdigest()


def _verify_image(path, image_manifest):
    """Check image existence/regular-file/size/SHA-256 against signed fields."""
    expected_length = image_manifest["byte_length"]
    try:
        st = os.stat(path)
    except OSError as exc:
        raise Fail("cannot stat image %s: %s" % (path, exc))
    need(stat.S_ISREG(st.st_mode), "image %s is not a regular file" % path)
    need(st.st_size == expected_length,
         "image byte length mismatch: manifest says %d, actual is %d"
         % (expected_length, st.st_size))
    need(st.st_size <= MAX_IMAGE_BYTES,
         "image %s is %d bytes, maximum is %d" % (path, st.st_size, MAX_IMAGE_BYTES))
    digest = hashlib.sha256()
    total = 0
    try:
        with open(path, "rb") as fh:
            st2 = os.fstat(fh.fileno())
            need(stat.S_ISREG(st2.st_mode) and st2.st_size == expected_length,
                 "image %s changed while opening" % path)
            while True:
                chunk = fh.read(HASH_CHUNK)
                if not chunk:
                    break
                total += len(chunk)
                need(total <= expected_length,
                     "image %s grew while reading: expected %d bytes"
                     % (path, expected_length))
                digest.update(chunk)
    except OSError as exc:
        raise Fail("cannot read image %s: %s" % (path, exc))
    need(total == expected_length,
         "image %s changed while reading: expected %d bytes, got %d"
         % (path, expected_length, total))
    actual = digest.hexdigest()
    need(actual == image_manifest["sha256"],
         "image SHA-256 mismatch: manifest says %s, actual is %s"
         % (image_manifest["sha256"], actual))
    return actual


def _same_path(a, b):
    if not a or not b:
        return False
    try:
        if os.path.exists(a) and os.path.exists(b) and os.path.samefile(a, b):
            return True
    except OSError:
        pass
    return os.path.realpath(os.path.abspath(a)) == os.path.realpath(os.path.abspath(b))


def _write_manifest(path, data):
    """Write canonical manifest bytes atomically to path (no partial file)."""
    directory = os.path.dirname(os.path.abspath(path)) or "."
    tmp = None
    try:
        fd, tmp = tempfile.mkstemp(prefix=".a2ota-manifest.", dir=directory)
        try:
            os.fchmod(fd, 0o644)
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
    except OSError as exc:
        raise Fail("cannot write manifest %s: %s" % (path, exc))
    finally:
        if tmp is not None:
            try:
                os.unlink(tmp)
            except OSError:
                pass


def cmd_create(args):
    slot = check_slot(args.slot)
    version = check_version(args.version)
    image_name = check_image_name(
        args.image_name if args.image_name is not None
        else os.path.basename(args.image))
    if args.out is not None:
        if not args.out:
            raise Fail("--out must be a non-empty path")
        for label, path in (("image", args.image),
                            ("HMAC key", args.hmac_key_file),
                            ("Ed25519 private key", args.ed25519_private_key)):
            if _same_path(args.out, path):
                raise Fail("refusing to overwrite input %s with --out: %s" % (label, path))
    if args.hmac_key_file is not None:
        alg = DEFAULT_HMAC_ALG
        key = _read_hmac_key(args.hmac_key_file)
        key_id = hashlib.sha256(key).hexdigest()
        ed_priv = None
    else:
        alg = "ed25519"
        ed_priv = args.ed25519_private_key
        der = _ed25519_der(ed_priv, True)
        key_id = hashlib.sha256(der).hexdigest()
        key = None

    byte_length, sha256 = _inspect_image(args.image)
    unsigned = {
        "schema": SCHEMA,
        "slot": slot,
        "version": version,
        "image": {
            "name": image_name,
            "byte_length": byte_length,
            "sha256": sha256,
        },
    }
    payload = canonical(unsigned)
    if alg == DEFAULT_HMAC_ALG:
        signature = hmac.new(key, payload, hashlib.sha256).digest()
    else:
        su = _sysupdate_module()
        try:
            signature = su.ed_sign(ed_priv, payload)
        except su.Fail as exc:
            raise Fail("Ed25519 sign failed: %s" % exc)
        need(len(signature) == SIG_LEN["ed25519"],
             "Ed25519 signer returned %d bytes, expected %d"
             % (len(signature), SIG_LEN["ed25519"]))
    manifest = dict(unsigned)
    manifest["signature"] = {
        "alg": alg,
        "key_id": key_id,
        "value": base64.b64encode(signature).decode("ascii"),
    }
    validate_manifest(manifest)
    raw = canonical(manifest) + b"\n"
    if args.out is None:
        sys.stdout.buffer.write(raw)
        sys.stdout.buffer.flush()
    else:
        _write_manifest(args.out, raw)
    return 0


def _verify_hmac(manifest, key_path):
    sig = manifest["signature"]
    need(sig["alg"] == DEFAULT_HMAC_ALG,
         "manifest signature alg is %r; --hmac-key-file only verifies "
         "%s" % (sig["alg"], DEFAULT_HMAC_ALG))
    key = _read_hmac_key(key_path)
    key_id = hashlib.sha256(key).hexdigest()
    need(hmac.compare_digest(key_id, sig["key_id"]),
         "signature key_id does not match the provided HMAC key")
    raw = decode_signature(manifest)
    expect = hmac.new(key, body(manifest), hashlib.sha256).digest()
    need(hmac.compare_digest(expect, raw),
         "HMAC-SHA256 signature verification failed")


def _verify_ed25519(manifest, pub_path):
    sig = manifest["signature"]
    need(sig["alg"] == "ed25519",
         "manifest signature alg is %r; --ed25519-public-key only verifies "
         "ed25519" % (sig["alg"],))
    der = _ed25519_der(pub_path, False)
    key_id = hashlib.sha256(der).hexdigest()
    need(hmac.compare_digest(key_id, sig["key_id"]),
         "signature key_id does not match the provided Ed25519 public key")
    raw = decode_signature(manifest)
    su = _sysupdate_module()
    try:
        ok = su.ed_verify(pub_path, body(manifest), raw)
    except su.Fail as exc:
        raise Fail("Ed25519 verify failed: %s" % exc)
    need(ok, "Ed25519 signature verification failed")


def cmd_verify(args):
    requested_slot = check_slot(args.slot)
    manifest = load_manifest(args.manifest)
    validate_manifest(manifest)
    if args.ed25519_public_key is not None:
        _verify_ed25519(manifest, args.ed25519_public_key)
    else:
        _verify_hmac(manifest, args.hmac_key_file)
    need(manifest["slot"] == requested_slot,
         "manifest slot %r does not match requested slot %r"
         % (manifest["slot"], requested_slot))
    sha256 = _verify_image(args.image, manifest["image"])
    image = manifest["image"]
    sig = manifest["signature"]
    result = {
        "schema": RESULT_SCHEMA,
        "ok": True,
        "slot": manifest["slot"],
        "version": manifest["version"],
        "image": {
            "name": image["name"],
            "byte_length": image["byte_length"],
            "sha256": sha256,
        },
        "alg": sig["alg"],
        "key_id": sig["key_id"],
    }
    if args.json:
        print(canonical(result).decode("ascii"))
    else:
        print("a2ota: OK slot=%s version=%s byte_length=%d sha256=%s alg=%s key_id=%s"
              % (manifest["slot"], manifest["version"], image["byte_length"],
                 sha256, sig["alg"], sig["key_id"]))
    return 0


def build_parser():
    parser = argparse.ArgumentParser(
        prog="a2ota.py",
        description="HOST-only signed A/B OTA artifact manifest create/verify "
                    "(a2ota/manifest/1)")
    sub = parser.add_subparsers(dest="command", required=True)

    c = sub.add_parser("create", help="create a deterministic signed manifest")
    c.add_argument("--image", required=True, help="payload file to hash and bind")
    c.add_argument("--slot", required=True, help="slot A or B")
    c.add_argument("--version", required=True, help="release version string")
    c.add_argument("--image-name", default=None,
                   help="manifest image basename (default: basename of --image)")
    c.add_argument("--out", default=None,
                   help="manifest output path (default: stdout)")
    keys = c.add_mutually_exclusive_group(required=True)
    keys.add_argument("--ed25519-private-key", default=None,
                      help="Ed25519 private key PEM (openssl backend)")
    keys.add_argument("--hmac-key-file", default=None,
                      help="raw 16..4096 byte HMAC-SHA256 key file")
    c.set_defaults(func=cmd_create)

    v = sub.add_parser("verify", help="verify manifest signature, slot and image")
    v.add_argument("--manifest", required=True, help="manifest JSON path")
    v.add_argument("--image", required=True, help="payload file to verify")
    v.add_argument("--slot", required=True, help="expected slot A or B")
    v.add_argument("--json", action="store_true",
                   help="emit canonical a2ota/result/1 JSON on success")
    keys = v.add_mutually_exclusive_group(required=True)
    keys.add_argument("--ed25519-public-key", default=None,
                      help="Ed25519 public key PEM (openssl backend)")
    keys.add_argument("--hmac-key-file", default=None,
                      help="raw 16..4096 byte HMAC-SHA256 key file")
    v.set_defaults(func=cmd_verify)
    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except Fail as exc:
        if getattr(args, "json", False):
            err = {"error": str(exc), "error_type": type(exc).__name__}
            print(canonical(err).decode("ascii"), file=sys.stderr)
        else:
            print("a2ota: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
