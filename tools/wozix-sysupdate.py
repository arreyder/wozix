#!/usr/bin/env python3
"""wozix-sysupdate -- HOST packer/verifier for signed A/B OTA slot images (A2-2039).

HOST-only reference implementation of the contract in
docs/architecture/wozix-sysupdate-ab.md.  It defines the bytes a future
guest ``sysupdate`` writer and boot selector must consume; it never touches
a card, a serial device or an emulator.

    wozix-sysupdate.py keygen      --out-key release.pem --out-pub release.pub
    wozix-sysupdate.py keyring-init   --pubkey release.pub --out keyring.json
    wozix-sysupdate.py keyring-add    --keyring keyring.json --pubkey next.pub
                                      [--status active|retired|revoked]
    wozix-sysupdate.py keyring-rotate --keyring keyring.json --pubkey next.pub
    wozix-sysupdate.py keyring-revoke --keyring keyring.json --key-id <64-hex>
    wozix-sysupdate.py keyring-show   --keyring keyring.json
    wozix-sysupdate.py pack        --image wozix.hdv --slot B --commit <40-hex>
                                   --source-date-epoch N --rollback-index N
                                   --signing-key release.pem [--version V]
                                   [--keyring keyring.json] [--out m.json]
    wozix-sysupdate.py verify      --manifest m.json --image wozix.hdv --slot B
                                   (--pubkey release.pub | --keyring keyring.json)
                                   [--bcb bcb.bin]
    wozix-sysupdate.py bcb-init    --out bcb.bin [--active A] [--dry-run]
    wozix-sysupdate.py bcb-show    --bcb bcb.bin
    wozix-sysupdate.py bcb-validate --bcb bcb.bin  (CRC/schema + rollback metadata invariants)
    wozix-sysupdate.py bcb-stage   --bcb bcb.bin --manifest m.json --image i.hdv
                                   --slot B (--pubkey release.pub | --keyring keyring.json)
                                   [--dry-run]
    wozix-sysupdate.py bcb-boot    --bcb bcb.bin [--dry-run]  (one simulated boot attempt)
    wozix-sysupdate.py bcb-commit  --bcb bcb.bin [--dry-run]  (booted slot reports healthy)

``--dry-run`` on the mutating BCB commands (``bcb-init``/``bcb-stage``/
``bcb-boot``/``bcb-commit``) performs all validation and computes the
resulting BCB view without creating or modifying the BCB file; JSON
results add ``dry_run: true`` and ``bcb_written: false``.

Every command accepts ``--json``.  ``bcb-show``/``keyring-show`` always emit
JSON views; the other commands emit one compact canonical
``wozix-sysupdate/result/1`` object on success (``pack --json`` requires
``--out`` so the manifest file and the JSON result do not collide on stdout).
Exit: 0 ok, 1 refused / verification failed, 2 usage.  With ``--json`` a
refusal emits ``{"error","error_type"}`` on stderr (stdout stays empty).
A2-2484: manifest/BCB/keyring writes are atomic (unique temp + fsync +
replace, never following legacy ``.new`` symlinks); pack/keygen/
keyring-init refuse same-path input/output collisions; schema validation
requires canonical base64 signature/pubkey values and bounds manifest and
keyring reads.
"""
import argparse
import base64
import binascii
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import zlib

SCHEMA = "wozix-sysupdate/manifest/2"
RESULT_SCHEMA = "wozix-sysupdate/result/1"
PRODUCT = "wozix"
DEVICE = "drive4"
SLOTS = ("A", "B")
IMAGE_SIZE = 16_777_216          # one Drive-4 style ProDOS volume, 32,768 x 512 B
CHUNK_SIZE = 65_536
NCHUNKS = IMAGE_SIZE // CHUNK_SIZE
MAX_TRIES = 3
SHA_RE = re.compile(r"\A[0-9a-f]{64}\Z")
COMMIT_RE = re.compile(r"\A[0-9a-f]{40}\Z")
TOP_KEYS = {"schema", "product", "release", "target", "image", "chunk_size", "chunks", "signature"}
RELEASE_KEYS = {"commit", "source_date_epoch", "version", "rollback_index"}
TARGET_KEYS = {"device", "slot"}
IMAGE_KEYS = {"size", "sha256"}
SIG_KEYS = {"alg", "key_id", "value"}

# Signing trust-policy keyring (host-side rotation / revocation).
KEYRING_SCHEMA = "wozix-sysupdate/keyring/1"
KEY_STATUSES = ("active", "retired", "revoked")
KEYRING_TOP_KEYS = {"schema", "product", "keys"}
KEYRING_KEY_KEYS = {"key_id", "pubkey", "status"}
ED25519_SPKI_PREFIX = bytes.fromhex("302a300506032b6570032100")
ED25519_SPKI_LEN = len(ED25519_SPKI_PREFIX) + 32
MAX_MANIFEST_BYTES = 1 << 20
MAX_KEYRING_BYTES = 1 << 20

# --- Boot Control Block (512 bytes, little-endian) ---------------------------
BCB_MAGIC = b"WZBC"
BCB_VERSION = 1
BCB_SIZE = 512
ST_EMPTY, ST_PENDING, ST_GOOD, ST_BAD = 0, 1, 2, 3
ST_NAMES = {ST_EMPTY: "empty", ST_PENDING: "pending", ST_GOOD: "good", ST_BAD: "bad"}
# header: magic4 ver1 active1 booted1 pad1 min_rollback u32 ; slot x2: state1 tries1 pad2 rbi u32 sha32
HDR = struct.Struct("<4sBBBBI")
SLOT = struct.Struct("<BBHI32s")
BOOTED_NONE = 0xFF


class Fail(Exception):
    pass


def _json_no_duplicates(pairs):
    out = {}
    for key, value in pairs:
        if key in out:
            raise ValueError("duplicate JSON key %r" % key)
        out[key] = value
    return out


def _json_reject_constant(name):
    raise ValueError("non-finite JSON constant %s" % name)


def _load_json_ascii(raw):
    return json.loads(raw.decode("ascii"),
                      object_pairs_hook=_json_no_duplicates,
                      parse_constant=_json_reject_constant)


def canonical(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("ascii")


def same_path(a, b):
    """True when *a* and *b* name the same existing file or path target."""
    if not a or not b:
        return False
    try:
        if os.path.exists(a) and os.path.exists(b) and os.path.samefile(a, b):
            return True
    except OSError:
        pass
    return os.path.realpath(os.path.abspath(a)) == os.path.realpath(os.path.abspath(b))


def atomic_write_bytes(path, data, mode=0o644):
    """Atomically replace *path* with *data*; never follow an output symlink.

    A unique temp file in the destination directory is fsynced and renamed
    over *path*, then the directory is fsynced. On failure the old target is
    untouched and the temp file is removed. Pre-existing ``<path>.new``
    entries are irrelevant (and may be symlinks) because mkstemp chooses a
    fresh name.
    """
    if not isinstance(path, str) or not path:
        raise Fail("output path must be a non-empty string")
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


def emit_json(obj):
    print(canonical(obj).decode("ascii"))


def emit_error(exc, args):
    """Refusal diagnostics: --json emits {"error","error_type"} on stderr."""
    if getattr(args, "json", False):
        err = {"error": str(exc), "error_type": type(exc).__name__}
        print(canonical(err).decode("ascii"), file=sys.stderr)
    else:
        print("FAIL: %s" % exc, file=sys.stderr)


def result(command, **fields):
    out = {"schema": RESULT_SCHEMA, "command": command, "ok": True}
    out.update(fields)
    return out


def signed_body(m):
    return canonical({k: v for k, v in m.items() if k != "signature"})


# --- openssl Ed25519 ----------------------------------------------------------

def _ossl(args, **kw):
    exe = os.environ.get("OPENSSL", "openssl")
    try:
        return subprocess.run([exe] + args, capture_output=True, **kw)
    except OSError as exc:
        raise Fail("openssl unavailable: %s" % exc)


def ed_sign(key, payload):
    with tempfile.TemporaryDirectory(prefix="wzsu.") as d:
        i, o = os.path.join(d, "in"), os.path.join(d, "sig")
        with open(i, "wb") as fh:
            fh.write(payload)
        p = _ossl(["pkeyutl", "-sign", "-rawin", "-inkey", key, "-in", i, "-out", o])
        if p.returncode:
            raise Fail("sign failed: %s" % p.stderr.decode(errors="replace").strip())
        with open(o, "rb") as fh:
            return fh.read()


def ed_verify(pub, payload, sig):
    with tempfile.TemporaryDirectory(prefix="wzsu.") as d:
        i, s = os.path.join(d, "in"), os.path.join(d, "sig")
        with open(i, "wb") as fh:
            fh.write(payload)
        with open(s, "wb") as fh:
            fh.write(sig)
        return _ossl(["pkeyutl", "-verify", "-rawin", "-pubin", "-inkey", pub,
                      "-in", i, "-sigfile", s]).returncode == 0


def key_id(pub):
    p = _ossl(["pkey", "-pubin", "-in", pub, "-outform", "DER"])
    if p.returncode:
        raise Fail("bad public key %s" % pub)
    return hashlib.sha256(p.stdout).hexdigest()


def private_key_id(key_path):
    p = _ossl(["pkey", "-in", key_path, "-pubout", "-outform", "DER"])
    if p.returncode:
        raise Fail("bad signing key")
    return hashlib.sha256(p.stdout).hexdigest()


def key_record_from_file(pub, status="active"):
    if status not in KEY_STATUSES:
        raise Fail("key status must be active, retired or revoked")
    p = _ossl(["pkey", "-pubin", "-in", pub, "-outform", "DER"])
    if p.returncode:
        raise Fail("bad public key %s" % pub)
    der = p.stdout
    if len(der) != ED25519_SPKI_LEN or not der.startswith(ED25519_SPKI_PREFIX):
        raise Fail("public key %s is not an Ed25519 SPKI key" % pub)
    return {"key_id": hashlib.sha256(der).hexdigest(),
            "pubkey": base64.b64encode(der).decode("ascii"),
            "status": status}


# --- image hashing ------------------------------------------------------------

def hash_image(path):
    """Return (whole sha256, [chunk sha256...]); refuse wrong size first."""
    size = os.path.getsize(path)
    if size != IMAGE_SIZE:
        raise Fail("image %s is %d bytes, expected %d (truncated or oversized)" % (path, size, IMAGE_SIZE))
    whole, chunks = hashlib.sha256(), []
    with open(path, "rb") as fh:
        for _ in range(NCHUNKS):
            data = fh.read(CHUNK_SIZE)
            if len(data) != CHUNK_SIZE:
                raise Fail("image truncated while reading")
            whole.update(data)
            chunks.append(hashlib.sha256(data).hexdigest())
    return whole.hexdigest(), chunks


# --- manifest -----------------------------------------------------------------

def check_slot(s):
    if s not in SLOTS:
        raise Fail("slot must be A or B, got %r" % (s,))
    return s


def validate_schema(m):
    def closed(obj, keys, where, optional=()):
        if not isinstance(obj, dict):
            raise Fail("%s is not an object" % where)
        extra = set(obj) - keys
        missing = keys - set(obj) - set(optional)
        if extra:
            raise Fail("%s has unknown keys %s" % (where, sorted(extra)))
        if missing:
            raise Fail("%s missing keys %s" % (where, sorted(missing)))
    closed(m, TOP_KEYS, "manifest")
    if m["schema"] != SCHEMA or m["product"] != PRODUCT:
        raise Fail("schema/product mismatch")
    r = m["release"]
    closed(r, RELEASE_KEYS, "release", optional=("version",))
    if not isinstance(r["commit"], str) or not COMMIT_RE.match(r["commit"]):
        raise Fail("release.commit must be 40 lowercase hex")
    for k in ("source_date_epoch", "rollback_index"):
        if not isinstance(r[k], int) or isinstance(r[k], bool) or not 0 <= r[k] < 2**32:
            raise Fail("release.%s must be u32" % k)
    if "version" in r and (not isinstance(r["version"], str) or not r["version"]):
        raise Fail("release.version must be a non-empty string")
    t = m["target"]
    closed(t, TARGET_KEYS, "target")
    if t["device"] != DEVICE:
        raise Fail("target.device must be %s (unit 1 / A2BENCH is never an OTA target)" % DEVICE)
    check_slot(t["slot"])
    im = m["image"]
    closed(im, IMAGE_KEYS, "image")
    if (isinstance(im["size"], bool) or not isinstance(im["size"], int)
            or im["size"] != IMAGE_SIZE or not isinstance(im["sha256"], str)
            or not SHA_RE.match(im["sha256"])):
        raise Fail("image.size/sha256 invalid")
    if (isinstance(m["chunk_size"], bool) or not isinstance(m["chunk_size"], int)
            or m["chunk_size"] != CHUNK_SIZE):
        raise Fail("chunk_size must be %d" % CHUNK_SIZE)
    c = m["chunks"]
    if not isinstance(c, list) or len(c) != NCHUNKS or not all(isinstance(x, str) and SHA_RE.match(x) for x in c):
        raise Fail("chunks must be exactly %d sha256 hex strings" % NCHUNKS)
    sig = m["signature"]
    closed(sig, SIG_KEYS, "signature")
    if sig["alg"] != "ed25519":
        raise Fail("signature.alg must be ed25519")
    if not isinstance(sig["key_id"], str) or not SHA_RE.match(sig["key_id"]):
        raise Fail("signature.key_id must be 64 lowercase hex")
    if not isinstance(sig["value"], str):
        raise Fail("signature.value must be base64 Ed25519 signature")
    try:
        raw_sig = base64.b64decode(sig["value"], validate=True)
    except (ValueError, binascii.Error):
        raise Fail("signature.value must be base64 Ed25519 signature")
    if len(raw_sig) != 64:
        raise Fail("signature.value must decode to 64 bytes")
    if base64.b64encode(raw_sig).decode("ascii") != sig["value"]:
        raise Fail("signature.value must be canonical base64")


def load_manifest(path):
    with open(path, "rb") as fh:
        raw = fh.read(MAX_MANIFEST_BYTES + 1)
    if len(raw) > MAX_MANIFEST_BYTES:
        raise Fail("manifest exceeds %d bytes" % MAX_MANIFEST_BYTES)
    try:
        m = _load_json_ascii(raw)
    except (UnicodeDecodeError, ValueError) as exc:
        raise Fail("manifest is not valid JSON (truncated?): %s" % exc)
    validate_schema(m)
    return m


# --- signing keyring (host-side rotation / revocation) ------------------------

def validate_keyring(kr):
    def closed(obj, keys, where):
        if not isinstance(obj, dict):
            raise Fail("%s is not an object" % where)
        extra = set(obj) - keys
        missing = keys - set(obj)
        if extra:
            raise Fail("%s has unknown keys %s" % (where, sorted(extra)))
        if missing:
            raise Fail("%s missing keys %s" % (where, sorted(missing)))

    closed(kr, KEYRING_TOP_KEYS, "keyring")
    if kr["schema"] != KEYRING_SCHEMA or kr["product"] != PRODUCT:
        raise Fail("keyring schema/product mismatch")
    keys = kr["keys"]
    if not isinstance(keys, list) or not keys:
        raise Fail("keyring.keys must be a non-empty list")
    seen = set()
    for i, rec in enumerate(keys):
        where = "keyring.keys[%d]" % i
        closed(rec, KEYRING_KEY_KEYS, where)
        kid = rec["key_id"]
        if not isinstance(kid, str) or not SHA_RE.match(kid):
            raise Fail("%s.key_id must be 64 lowercase hex" % where)
        if kid in seen:
            raise Fail("duplicate key_id %s in keyring" % kid)
        if rec["status"] not in KEY_STATUSES:
            raise Fail("%s.status must be one of %s" % (where, "/".join(KEY_STATUSES)))
        if not isinstance(rec["pubkey"], str):
            raise Fail("%s.pubkey must be base64 SPKI DER" % where)
        try:
            der = base64.b64decode(rec["pubkey"], validate=True)
        except (ValueError, binascii.Error):
            raise Fail("%s.pubkey is not valid base64" % where)
        if len(der) != ED25519_SPKI_LEN or not der.startswith(ED25519_SPKI_PREFIX):
            raise Fail("%s.pubkey is not an Ed25519 SPKI key" % where)
        if base64.b64encode(der).decode("ascii") != rec["pubkey"]:
            raise Fail("%s.pubkey must be canonical base64" % where)
        if hashlib.sha256(der).hexdigest() != kid:
            raise Fail("%s.key_id does not equal sha256(pubkey DER)" % where)
        seen.add(kid)


def load_keyring(path):
    with open(path, "rb") as fh:
        raw = fh.read(MAX_KEYRING_BYTES + 1)
    if len(raw) > MAX_KEYRING_BYTES:
        raise Fail("keyring exceeds %d bytes" % MAX_KEYRING_BYTES)
    try:
        kr = _load_json_ascii(raw)
    except (UnicodeDecodeError, ValueError) as exc:
        raise Fail("keyring is not valid JSON (truncated?): %s" % exc)
    validate_keyring(kr)
    return kr


def write_keyring(path, kr):
    out = {"schema": KEYRING_SCHEMA, "product": PRODUCT,
           "keys": sorted(kr["keys"], key=lambda r: r["key_id"])}
    validate_keyring(out)
    atomic_write_bytes(path, canonical(out) + b"\n")


def keyring_find(kr, kid):
    for rec in kr["keys"]:
        if rec["key_id"] == kid:
            return rec
    return None


def keyring_view(kr):
    return {"schema": KEYRING_SCHEMA, "product": PRODUCT,
            "keys": [{"key_id": r["key_id"], "status": r["status"]}
                     for r in sorted(kr["keys"], key=lambda r: r["key_id"])]}


def verify_manifest(m, image, slot, pub=None, bcb=None, keyring=None):
    """Fail-closed order: schema -> signature -> slot binding -> rollback -> image."""
    validate_schema(m)
    if (pub is None) == (keyring is None):
        raise Fail("verify requires exactly one of pubkey or keyring")
    if keyring is not None:
        validate_keyring(keyring)
        kid = m["signature"]["key_id"]
        rec = keyring_find(keyring, kid)
        if rec is None:
            raise Fail("signature key_id %s is not in the trusted keyring" % kid)
        if rec["status"] == "revoked":
            raise Fail("signature key %s is revoked" % kid)
        with tempfile.TemporaryDirectory(prefix="wzsu-kr.") as d:
            der = os.path.join(d, "pub.der")
            pem = os.path.join(d, "pub.pem")
            with open(der, "wb") as fh:
                fh.write(base64.b64decode(rec["pubkey"]))
            p = _ossl(["pkey", "-pubin", "-inform", "DER", "-in", der,
                       "-outform", "PEM", "-out", pem])
            if p.returncode:
                raise Fail("keyring public key %s invalid" % kid)
            try:
                sig = base64.b64decode(m["signature"]["value"], validate=True)
            except (ValueError, binascii.Error):
                raise Fail("signature value is not base64")
            if len(sig) != 64 or not ed_verify(pem, signed_body(m), sig):
                raise Fail("Ed25519 signature invalid (manifest tampered or wrong key)")
    else:
        if m["signature"]["key_id"] != key_id(pub):
            raise Fail("signature key_id does not match trusted pubkey")
        try:
            sig = base64.b64decode(m["signature"]["value"], validate=True)
        except (ValueError, binascii.Error):
            raise Fail("signature value is not base64")
        if len(sig) != 64 or not ed_verify(pub, signed_body(m), sig):
            raise Fail("Ed25519 signature invalid (manifest tampered or wrong key)")
    if m["target"]["slot"] != check_slot(slot):
        raise Fail("wrong slot: manifest is signed for slot %s, write target is slot %s"
                   % (m["target"]["slot"], slot))
    if bcb is not None:
        validate_bcb_metadata(bcb)
        if slot == SLOTS[bcb["active"]]:
            raise Fail("refusing to stage into the active slot %s" % slot)
        if m["release"]["rollback_index"] < bcb["min_rollback"]:
            raise Fail("rollback refused: rollback_index %d < device minimum %d"
                       % (m["release"]["rollback_index"], bcb["min_rollback"]))
    whole, chunks = hash_image(image)
    for i, (want, got) in enumerate(zip(m["chunks"], chunks)):
        if want != got:
            raise Fail("chunk %d sha256 mismatch" % i)
    if whole != m["image"]["sha256"]:
        raise Fail("whole-image sha256 mismatch")
    return whole


# --- BCB ----------------------------------------------------------------------

def bcb_pack(b):
    body = HDR.pack(BCB_MAGIC, BCB_VERSION, b["active"], b["booted"], 0, b["min_rollback"])
    for s in b["slots"]:
        body += SLOT.pack(s["state"], s["tries"], 0, s["rbi"], bytes.fromhex(s["sha256"]))
    body = body.ljust(BCB_SIZE - 4, b"\0")
    return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)


def bcb_unpack(raw):
    if len(raw) != BCB_SIZE:
        raise Fail("BCB is %d bytes, expected %d (truncated)" % (len(raw), BCB_SIZE))
    if struct.unpack("<I", raw[-4:])[0] != zlib.crc32(raw[:-4]) & 0xFFFFFFFF:
        raise Fail("BCB CRC32 mismatch")
    magic, ver, active, booted, pad, minrb = HDR.unpack_from(raw, 0)
    if magic != BCB_MAGIC or ver != BCB_VERSION or active > 1 or booted not in (0, 1, BOOTED_NONE):
        raise Fail("BCB header invalid")
    if pad != 0:
        raise Fail("BCB header reserved pad is nonzero")
    slots = []
    for i in range(2):
        st, tries, spad, rbi, sha = SLOT.unpack_from(raw, HDR.size + i * SLOT.size)
        if st not in ST_NAMES or tries > MAX_TRIES:
            raise Fail("BCB slot %s invalid" % SLOTS[i])
        if spad != 0:
            raise Fail("BCB slot %s reserved pad is nonzero" % SLOTS[i])
        slots.append({"state": st, "tries": tries, "rbi": rbi, "sha256": sha.hex()})
    used = HDR.size + 2 * SLOT.size
    if raw[used:BCB_SIZE - 4] != bytes(BCB_SIZE - 4 - used):
        raise Fail("BCB reserved bytes are nonzero")
    return {"active": active, "booted": booted, "min_rollback": minrb, "slots": slots}


def bcb_read(p):
    with open(p, "rb") as fh:
        return bcb_unpack(fh.read())


def bcb_write(p, b):
    # Single 512-byte block replacement on the guest; symlink-safe on host.
    atomic_write_bytes(p, bcb_pack(b))


def bcb_view(b):
    return {"active": SLOTS[b["active"]],
            "booted": None if b["booted"] == BOOTED_NONE else SLOTS[b["booted"]],
            "min_rollback": b["min_rollback"],
            "slots": {SLOTS[i]: {"state": ST_NAMES[s["state"]], "tries": s["tries"],
                                 "rollback_index": s["rbi"], "sha256": s["sha256"]}
                      for i, s in enumerate(b["slots"])}}


def validate_bcb_metadata(b):
    """Check rollback/boot metadata invariants (wozix-ota-guest.md section 2.1).

    CRC/schema validation happens in bcb_unpack; this gate refuses a
    CRC-valid BCB whose active/min_rollback/tries fields are inconsistent.
    """
    ai = b["active"]
    active = b["slots"][ai]
    if active["state"] != ST_GOOD:
        raise Fail("BCB active slot %s is %s, expected good"
                   % (SLOTS[ai], ST_NAMES[active["state"]]))
    if active["tries"] != 0:
        raise Fail("BCB active slot %s has tries=%d, expected 0"
                   % (SLOTS[ai], active["tries"]))
    if b["min_rollback"] != active["rbi"]:
        raise Fail("BCB min_rollback %d does not match active slot rollback_index %d"
                   % (b["min_rollback"], active["rbi"]))
    pending = []
    for i, s in enumerate(b["slots"]):
        if s["state"] == ST_PENDING:
            pending.append(SLOTS[i])
            if s["rbi"] < b["min_rollback"]:
                raise Fail("BCB pending slot %s rollback_index %d < min_rollback %d"
                           % (SLOTS[i], s["rbi"], b["min_rollback"]))
        elif s["tries"] != 0:
            raise Fail("BCB slot %s is %s with tries=%d, expected 0"
                       % (SLOTS[i], ST_NAMES[s["state"]], s["tries"]))
    if len(pending) > 1:
        raise Fail("BCB has more than one pending slot: %s" % ",".join(pending))
    if b["booted"] != BOOTED_NONE:
        bs = b["slots"][b["booted"]]
        if bs["state"] not in (ST_PENDING, ST_GOOD):
            raise Fail("BCB booted slot %s is %s, expected pending or good"
                       % (SLOTS[b["booted"]], ST_NAMES[bs["state"]]))


def boot_select(b):
    """Pure boot-selector decision (what the guest boot stub will do).

    1. a PENDING slot with tries>0 is tried first (tries -= 1);
    2. a PENDING slot with tries==0 becomes BAD;
    3. otherwise boot the active slot if GOOD, else the other GOOD slot;
    4. no bootable slot -> refuse (stay on recovery)."""
    for i, s in enumerate(b["slots"]):
        if s["state"] == ST_PENDING and s["tries"] == 0:
            s["state"] = ST_BAD
    for i, s in enumerate(b["slots"]):
        if s["state"] == ST_PENDING:
            s["tries"] -= 1
            b["booted"] = i
            return i
    for i in (b["active"], 1 - b["active"]):
        if b["slots"][i]["state"] == ST_GOOD and b["slots"][i]["rbi"] >= b["min_rollback"]:
            b["booted"] = i
            return i
    b["booted"] = BOOTED_NONE
    return None


# --- commands -----------------------------------------------------------------

def cmd_keygen(a):
    if not a.out_key or not a.out_pub:
        raise Fail("key output paths must be non-empty")
    if same_path(a.out_key, a.out_pub):
        raise Fail("refusing to use the same path for --out-key and --out-pub")
    with tempfile.TemporaryDirectory(prefix="wzsu.keygen.") as d:
        tmp_key = os.path.join(d, "key.pem")
        tmp_pub = os.path.join(d, "pub.pem")
        p = _ossl(["genpkey", "-algorithm", "ed25519", "-out", tmp_key])
        q = _ossl(["pkey", "-in", tmp_key, "-pubout", "-out", tmp_pub])
        if p.returncode or q.returncode:
            raise Fail("keygen failed: %s"
                       % (p.stderr or q.stderr).decode(errors="replace").strip())
        kid = key_id(tmp_pub)
        with open(tmp_key, "rb") as fh:
            key_bytes = fh.read()
        with open(tmp_pub, "rb") as fh:
            pub_bytes = fh.read()
    atomic_write_bytes(a.out_key, key_bytes, mode=0o600)
    atomic_write_bytes(a.out_pub, pub_bytes, mode=0o644)
    if a.json:
        emit_json(result("keygen", key_id=kid, out_key=a.out_key, out_pub=a.out_pub))
    else:
        print("key_id %s" % kid)


def cmd_pack(a):
    if not isinstance(a.commit, str) or not COMMIT_RE.match(a.commit):
        raise Fail("--commit must be 40 lowercase hex")
    slot = check_slot(a.slot)
    if (isinstance(a.source_date_epoch, bool)
            or not isinstance(a.source_date_epoch, int)
            or not 0 <= a.source_date_epoch < 2**32):
        raise Fail("release.source_date_epoch must be u32")
    if (isinstance(a.rollback_index, bool)
            or not isinstance(a.rollback_index, int)
            or not 0 <= a.rollback_index < 2**32):
        raise Fail("release.rollback_index must be u32")
    if a.version is not None and (not isinstance(a.version, str) or not a.version):
        raise Fail("release.version must be a non-empty string")
    if not a.signing_key:
        raise Fail("--signing-key must be a non-empty path")
    if a.keyring is not None and not a.keyring:
        raise Fail("--keyring must be a non-empty path")
    if a.out is not None:
        if not a.out:
            raise Fail("--out must be a non-empty path")
        for label, path in (("image", a.image), ("signing key", a.signing_key),
                            ("keyring", a.keyring)):
            if same_path(a.out, path):
                raise Fail("refusing to overwrite input %s with --out: %s" % (label, path))
    kid = private_key_id(a.signing_key)
    if a.keyring is not None:
        kr = load_keyring(a.keyring)
        rec = keyring_find(kr, kid)
        if rec is None:
            raise Fail("signing key %s is not in the trusted keyring" % kid)
        if rec["status"] != "active":
            raise Fail("signing key %s is %s, not active" % (kid, rec["status"]))
    whole, chunks = hash_image(a.image)
    release = {"commit": a.commit, "source_date_epoch": a.source_date_epoch,
               "rollback_index": a.rollback_index}
    if a.version:
        release["version"] = a.version
    m = {"schema": SCHEMA, "product": PRODUCT, "release": release,
         "target": {"device": DEVICE, "slot": slot},
         "image": {"size": IMAGE_SIZE, "sha256": whole},
         "chunk_size": CHUNK_SIZE, "chunks": chunks}
    sig = ed_sign(a.signing_key, signed_body(m))
    m["signature"] = {"alg": "ed25519", "key_id": kid, "value": base64.b64encode(sig).decode()}
    validate_schema(m)
    data = canonical(m) + b"\n"
    if a.out is not None:
        atomic_write_bytes(a.out, data)
    else:
        sys.stdout.buffer.write(data)
    if a.json:
        emit_json(result("pack", manifest_schema=SCHEMA,
                         manifest_sha256=hashlib.sha256(data).hexdigest(),
                         out=a.out, slot=m["target"]["slot"],
                         rollback_index=m["release"]["rollback_index"],
                         commit=m["release"]["commit"],
                         image_sha256=m["image"]["sha256"], key_id=kid,
                         source_date_epoch=m["release"]["source_date_epoch"],
                         version=m["release"].get("version")))


def cmd_verify(a):
    m = load_manifest(a.manifest)
    bcb = bcb_read(a.bcb) if a.bcb is not None else None
    if a.keyring is not None and not a.keyring:
        raise Fail("--keyring must be a non-empty path")
    if bcb is not None:
        validate_bcb_metadata(bcb)
    kr = load_keyring(a.keyring) if a.keyring is not None else None
    whole = verify_manifest(m, a.image, a.slot, pub=a.pubkey, bcb=bcb, keyring=kr)
    if a.json:
        emit_json(result("verify", manifest_schema=SCHEMA, slot=a.slot,
                         rollback_index=m["release"]["rollback_index"],
                         sha256=whole, key_id=m["signature"]["key_id"],
                         bcb_view=bcb_view(bcb) if bcb is not None else None))
    else:
        print("OK slot=%s rollback_index=%d sha256=%s" % (a.slot, m["release"]["rollback_index"], whole))


def _dry_run_result(command, dry_run, **fields):
    out = result(command, **fields)
    if dry_run:
        out.update({"dry_run": True, "bcb_written": False})
    return out


def cmd_bcb_init(a):
    if not a.out:
        raise Fail("--out must be a non-empty path")
    act = SLOTS.index(check_slot(a.active))
    slots = [{"state": ST_EMPTY, "tries": 0, "rbi": 0, "sha256": "00" * 32} for _ in SLOTS]
    slots[act] = {"state": ST_GOOD, "tries": 0, "rbi": 0, "sha256": "00" * 32}
    b = {"active": act, "booted": BOOTED_NONE, "min_rollback": 0, "slots": slots}
    if not a.dry_run:
        bcb_write(a.out, b)
    if a.json:
        emit_json(_dry_run_result("bcb-init", a.dry_run, out=a.out, bcb_view=bcb_view(b)))
    elif a.dry_run:
        print("dry-run bcb-init active=%s (bcb not written)" % SLOTS[act])


def cmd_bcb_show(a):
    print(json.dumps(bcb_view(bcb_read(a.bcb)), sort_keys=True))


def cmd_bcb_validate(a):
    b = bcb_read(a.bcb)
    validate_bcb_metadata(b)
    if a.json:
        emit_json(result("bcb-validate", bcb=a.bcb, bcb_view=bcb_view(b)))
    else:
        v = bcb_view(b)
        print("OK bcb active=%s booted=%s min_rollback=%d slot_A=%s slot_B=%s"
              % (v["active"], v["booted"] or "none", v["min_rollback"],
                 v["slots"]["A"]["state"], v["slots"]["B"]["state"]))


def cmd_bcb_stage(a):
    b = bcb_read(a.bcb)
    if a.keyring is not None and not a.keyring:
        raise Fail("--keyring must be a non-empty path")
    validate_bcb_metadata(b)
    m = load_manifest(a.manifest)
    kr = load_keyring(a.keyring) if a.keyring is not None else None
    whole = verify_manifest(m, a.image, a.slot, pub=a.pubkey, bcb=b, keyring=kr)
    i = SLOTS.index(a.slot)
    b["slots"][i] = {"state": ST_PENDING, "tries": MAX_TRIES,
                     "rbi": m["release"]["rollback_index"], "sha256": whole}
    validate_bcb_metadata(b)
    if not a.dry_run:
        bcb_write(a.bcb, b)
    if a.json:
        emit_json(_dry_run_result("bcb-stage", a.dry_run, bcb=a.bcb, slot=a.slot,
                                  rollback_index=m["release"]["rollback_index"],
                                  sha256=whole, pending_tries=MAX_TRIES,
                                  bcb_view=bcb_view(b)))
    elif a.dry_run:
        print("dry-run staged slot=%s pending tries=%d (bcb unchanged)"
              % (a.slot, MAX_TRIES))
    else:
        print("staged slot=%s pending tries=%d" % (a.slot, MAX_TRIES))


def cmd_bcb_boot(a):
    b = bcb_read(a.bcb)
    validate_bcb_metadata(b)
    i = boot_select(b)
    validate_bcb_metadata(b)
    if i is None:
        raise Fail("no bootable slot")
    if not a.dry_run:
        bcb_write(a.bcb, b)
    if a.json:
        emit_json(_dry_run_result("bcb-boot", a.dry_run, slot=SLOTS[i],
                                  bcb=a.bcb, bcb_view=bcb_view(b)))
    elif a.dry_run:
        print("dry-run boot slot=%s (bcb unchanged)" % SLOTS[i])
    else:
        print("boot slot=%s" % SLOTS[i])


def cmd_bcb_commit(a):
    b = bcb_read(a.bcb)
    validate_bcb_metadata(b)
    i = b["booted"]
    if i == BOOTED_NONE or b["slots"][i]["state"] not in (ST_PENDING, ST_GOOD):
        raise Fail("nothing booted to commit")
    s = b["slots"][i]
    s["state"], s["tries"] = ST_GOOD, 0
    b["active"] = i
    b["min_rollback"] = max(b["min_rollback"], s["rbi"])
    validate_bcb_metadata(b)
    if not a.dry_run:
        bcb_write(a.bcb, b)
    if a.json:
        emit_json(_dry_run_result("bcb-commit", a.dry_run, slot=SLOTS[i],
                                  min_rollback=b["min_rollback"], bcb=a.bcb,
                                  bcb_view=bcb_view(b)))
    elif a.dry_run:
        print("dry-run committed slot=%s min_rollback=%d (bcb unchanged)"
              % (SLOTS[i], b["min_rollback"]))
    else:
        print("committed slot=%s min_rollback=%d" % (SLOTS[i], b["min_rollback"]))


def cmd_keyring_init(a):
    if not a.out:
        raise Fail("--out must be a non-empty path")
    if same_path(a.out, a.pubkey):
        raise Fail("refusing to overwrite input public key with keyring --out")
    rec = key_record_from_file(a.pubkey, "active")
    write_keyring(a.out, {"schema": KEYRING_SCHEMA, "product": PRODUCT, "keys": [rec]})
    if a.json:
        emit_json(result("keyring-init", out=a.out, key_id=rec["key_id"], status="active"))
    else:
        print("keyring %s key_id %s status active" % (a.out, rec["key_id"]))


def cmd_keyring_add(a):
    kr = load_keyring(a.keyring)
    rec = key_record_from_file(a.pubkey, a.status)
    if keyring_find(kr, rec["key_id"]) is not None:
        raise Fail("key %s already in keyring" % rec["key_id"])
    kr["keys"].append(rec)
    write_keyring(a.keyring, kr)
    if a.json:
        emit_json(result("keyring-add", keyring=a.keyring, key_id=rec["key_id"],
                         status=rec["status"]))
    else:
        print("added key_id %s status %s" % (rec["key_id"], rec["status"]))


def cmd_keyring_rotate(a):
    kr = load_keyring(a.keyring)
    rec = key_record_from_file(a.pubkey, "active")
    if keyring_find(kr, rec["key_id"]) is not None:
        raise Fail("key %s already in keyring" % rec["key_id"])
    retired = 0
    for k in kr["keys"]:
        if k["status"] == "active":
            k["status"] = "retired"
            retired += 1
    kr["keys"].append(rec)
    write_keyring(a.keyring, kr)
    if a.json:
        emit_json(result("keyring-rotate", keyring=a.keyring,
                         active_key_id=rec["key_id"], retired=retired))
    else:
        print("rotated: active key_id %s; retired %d key(s)" % (rec["key_id"], retired))


def cmd_keyring_revoke(a):
    kr = load_keyring(a.keyring)
    rec = keyring_find(kr, a.key_id)
    if rec is None:
        raise Fail("key_id %s not found in keyring" % a.key_id)
    rec["status"] = "revoked"
    write_keyring(a.keyring, kr)
    if a.json:
        emit_json(result("keyring-revoke", keyring=a.keyring, key_id=rec["key_id"],
                         status="revoked"))
    else:
        print("revoked key_id %s" % rec["key_id"])


def cmd_keyring_show(a):
    print(json.dumps(keyring_view(load_keyring(a.keyring)), sort_keys=True))


def main(argv=None):
    ap = argparse.ArgumentParser(prog="wozix-sysupdate")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("keygen"); p.add_argument("--out-key", required=True); p.add_argument("--out-pub", required=True)
    p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_keygen)
    p = sub.add_parser("keyring-init")
    p.add_argument("--pubkey", required=True); p.add_argument("--out", required=True)
    p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_keyring_init)
    p = sub.add_parser("keyring-add")
    p.add_argument("--keyring", required=True); p.add_argument("--pubkey", required=True)
    p.add_argument("--status", choices=KEY_STATUSES, default="active")
    p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_keyring_add)
    p = sub.add_parser("keyring-rotate")
    p.add_argument("--keyring", required=True); p.add_argument("--pubkey", required=True)
    p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_keyring_rotate)
    p = sub.add_parser("keyring-revoke")
    p.add_argument("--keyring", required=True); p.add_argument("--key-id", required=True, dest="key_id")
    p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_keyring_revoke)
    p = sub.add_parser("keyring-show")
    p.add_argument("--keyring", required=True)
    p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_keyring_show)
    p = sub.add_parser("pack")
    for k in ("--image", "--slot", "--commit", "--signing-key"):
        p.add_argument(k, required=True)
    p.add_argument("--source-date-epoch", type=int, required=True)
    p.add_argument("--rollback-index", type=int, required=True)
    p.add_argument("--version"); p.add_argument("--out"); p.add_argument("--keyring")
    p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_pack)
    for name, fn in (("verify", cmd_verify), ("bcb-stage", cmd_bcb_stage)):
        p = sub.add_parser(name)
        for k in ("--manifest", "--image", "--slot"):
            p.add_argument(k, required=True)
        g = p.add_mutually_exclusive_group(required=True)
        g.add_argument("--pubkey"); g.add_argument("--keyring")
        if name == "verify":
            p.add_argument("--bcb")
        else:
            p.add_argument("--bcb", required=True)
            p.add_argument("--dry-run", action="store_true")
        p.add_argument("--json", action="store_true")
        p.set_defaults(fn=fn)
    p = sub.add_parser("bcb-init"); p.add_argument("--out", required=True); p.add_argument("--active", default="A")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_bcb_init)
    for name, fn in (("bcb-show", cmd_bcb_show), ("bcb-validate", cmd_bcb_validate),
                     ("bcb-boot", cmd_bcb_boot), ("bcb-commit", cmd_bcb_commit)):
        p = sub.add_parser(name); p.add_argument("--bcb", required=True)
        if name in ("bcb-boot", "bcb-commit"):
            p.add_argument("--dry-run", action="store_true")
        p.add_argument("--json", action="store_true"); p.set_defaults(fn=fn)
    a = ap.parse_args(argv)
    if a.cmd == "pack" and a.json and not a.out:
        ap.error("pack --json requires --out (manifest to file, JSON result to stdout)")
    try:
        a.fn(a)
    except (Fail, OSError) as exc:
        emit_error(exc, a)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
