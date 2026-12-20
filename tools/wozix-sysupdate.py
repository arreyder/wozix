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
    wozix-sysupdate.py bcb-init    --out bcb.bin [--active A]
    wozix-sysupdate.py bcb-show    --bcb bcb.bin
    wozix-sysupdate.py bcb-stage   --bcb bcb.bin --manifest m.json --image i.hdv
                                   --slot B (--pubkey release.pub | --keyring keyring.json)
    wozix-sysupdate.py bcb-boot    --bcb bcb.bin       (one simulated boot attempt)
    wozix-sysupdate.py bcb-commit  --bcb bcb.bin       (booted slot reports healthy)

Exit: 0 ok, 1 refused / verification failed, 2 usage.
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
PRODUCT = "wozix"
DEVICE = "drive4"
SLOTS = ("A", "B")
IMAGE_SIZE = 16_777_216          # one Drive-4 style ProDOS volume, 32,768 x 512 B
CHUNK_SIZE = 65_536
NCHUNKS = IMAGE_SIZE // CHUNK_SIZE
MAX_TRIES = 3
SHA_RE = re.compile(r"^[0-9a-f]{64}$")
COMMIT_RE = re.compile(r"^[0-9a-f]{40}$")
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


def canonical(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("ascii")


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
    if not COMMIT_RE.match(str(r["commit"])):
        raise Fail("release.commit must be 40 lowercase hex")
    for k in ("source_date_epoch", "rollback_index"):
        if not isinstance(r[k], int) or isinstance(r[k], bool) or not 0 <= r[k] < 2**32:
            raise Fail("release.%s must be u32" % k)
    t = m["target"]
    closed(t, TARGET_KEYS, "target")
    if t["device"] != DEVICE:
        raise Fail("target.device must be %s (unit 1 / A2BENCH is never an OTA target)" % DEVICE)
    check_slot(t["slot"])
    im = m["image"]
    closed(im, IMAGE_KEYS, "image")
    if im["size"] != IMAGE_SIZE or not SHA_RE.match(str(im["sha256"])):
        raise Fail("image.size/sha256 invalid")
    if m["chunk_size"] != CHUNK_SIZE:
        raise Fail("chunk_size must be %d" % CHUNK_SIZE)
    c = m["chunks"]
    if not isinstance(c, list) or len(c) != NCHUNKS or not all(isinstance(x, str) and SHA_RE.match(x) for x in c):
        raise Fail("chunks must be exactly %d sha256 hex strings" % NCHUNKS)
    sig = m["signature"]
    closed(sig, SIG_KEYS, "signature")
    if sig["alg"] != "ed25519":
        raise Fail("signature.alg must be ed25519")


def load_manifest(path):
    raw = open(path, "rb").read()
    try:
        m = json.loads(raw.decode("ascii"))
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
        if hashlib.sha256(der).hexdigest() != kid:
            raise Fail("%s.key_id does not equal sha256(pubkey DER)" % where)
        seen.add(kid)


def load_keyring(path):
    with open(path, "rb") as fh:
        raw = fh.read()
    try:
        kr = json.loads(raw.decode("ascii"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise Fail("keyring is not valid JSON (truncated?): %s" % exc)
    validate_keyring(kr)
    return kr


def write_keyring(path, kr):
    out = {"schema": KEYRING_SCHEMA, "product": PRODUCT,
           "keys": sorted(kr["keys"], key=lambda r: r["key_id"])}
    validate_keyring(out)
    tmp = path + ".new"
    with open(tmp, "wb") as fh:
        fh.write(canonical(out) + b"\n")
    os.replace(tmp, path)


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
            except ValueError:
                raise Fail("signature value is not base64")
            if len(sig) != 64 or not ed_verify(pem, signed_body(m), sig):
                raise Fail("Ed25519 signature invalid (manifest tampered or wrong key)")
    else:
        if m["signature"]["key_id"] != key_id(pub):
            raise Fail("signature key_id does not match trusted pubkey")
        try:
            sig = base64.b64decode(m["signature"]["value"], validate=True)
        except ValueError:
            raise Fail("signature value is not base64")
        if len(sig) != 64 or not ed_verify(pub, signed_body(m), sig):
            raise Fail("Ed25519 signature invalid (manifest tampered or wrong key)")
    if m["target"]["slot"] != check_slot(slot):
        raise Fail("wrong slot: manifest is signed for slot %s, write target is slot %s"
                   % (m["target"]["slot"], slot))
    if bcb is not None:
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
    magic, ver, active, booted, _, minrb = HDR.unpack_from(raw, 0)
    if magic != BCB_MAGIC or ver != BCB_VERSION or active > 1 or booted not in (0, 1, BOOTED_NONE):
        raise Fail("BCB header invalid")
    slots = []
    for i in range(2):
        st, tries, _, rbi, sha = SLOT.unpack_from(raw, HDR.size + i * SLOT.size)
        if st not in ST_NAMES or tries > MAX_TRIES:
            raise Fail("BCB slot %s invalid" % SLOTS[i])
        slots.append({"state": st, "tries": tries, "rbi": rbi, "sha256": sha.hex()})
    return {"active": active, "booted": booted, "min_rollback": minrb, "slots": slots}


def bcb_read(p):
    return bcb_unpack(open(p, "rb").read())


def bcb_write(p, b):
    tmp = p + ".new"
    open(tmp, "wb").write(bcb_pack(b))
    os.replace(tmp, p)  # single 512-byte block write on the guest


def bcb_view(b):
    return {"active": SLOTS[b["active"]],
            "booted": None if b["booted"] == BOOTED_NONE else SLOTS[b["booted"]],
            "min_rollback": b["min_rollback"],
            "slots": {SLOTS[i]: {"state": ST_NAMES[s["state"]], "tries": s["tries"],
                                 "rollback_index": s["rbi"], "sha256": s["sha256"]}
                      for i, s in enumerate(b["slots"])}}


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
    p = _ossl(["genpkey", "-algorithm", "ed25519", "-out", a.out_key])
    q = _ossl(["pkey", "-in", a.out_key, "-pubout", "-out", a.out_pub])
    if p.returncode or q.returncode:
        raise Fail("keygen failed")
    print("key_id %s" % key_id(a.out_pub))


def cmd_pack(a):
    if not COMMIT_RE.match(a.commit):
        raise Fail("--commit must be 40 lowercase hex")
    kid = private_key_id(a.signing_key)
    if a.keyring:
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
         "target": {"device": DEVICE, "slot": check_slot(a.slot)},
         "image": {"size": IMAGE_SIZE, "sha256": whole},
         "chunk_size": CHUNK_SIZE, "chunks": chunks}
    sig = ed_sign(a.signing_key, signed_body(m))
    m["signature"] = {"alg": "ed25519", "key_id": kid, "value": base64.b64encode(sig).decode()}
    validate_schema(m)
    data = canonical(m) + b"\n"
    if a.out:
        open(a.out, "wb").write(data)
    else:
        sys.stdout.buffer.write(data)


def cmd_verify(a):
    m = load_manifest(a.manifest)
    bcb = bcb_read(a.bcb) if a.bcb else None
    kr = load_keyring(a.keyring) if a.keyring else None
    whole = verify_manifest(m, a.image, a.slot, pub=a.pubkey, bcb=bcb, keyring=kr)
    print("OK slot=%s rollback_index=%d sha256=%s" % (a.slot, m["release"]["rollback_index"], whole))


def cmd_bcb_init(a):
    act = SLOTS.index(check_slot(a.active))
    slots = [{"state": ST_EMPTY, "tries": 0, "rbi": 0, "sha256": "00" * 32} for _ in SLOTS]
    slots[act] = {"state": ST_GOOD, "tries": 0, "rbi": 0, "sha256": "00" * 32}
    bcb_write(a.out, {"active": act, "booted": BOOTED_NONE, "min_rollback": 0, "slots": slots})


def cmd_bcb_show(a):
    print(json.dumps(bcb_view(bcb_read(a.bcb)), sort_keys=True))


def cmd_bcb_stage(a):
    b = bcb_read(a.bcb)
    m = load_manifest(a.manifest)
    kr = load_keyring(a.keyring) if a.keyring else None
    whole = verify_manifest(m, a.image, a.slot, pub=a.pubkey, bcb=b, keyring=kr)
    i = SLOTS.index(a.slot)
    b["slots"][i] = {"state": ST_PENDING, "tries": MAX_TRIES,
                     "rbi": m["release"]["rollback_index"], "sha256": whole}
    bcb_write(a.bcb, b)
    print("staged slot=%s pending tries=%d" % (a.slot, MAX_TRIES))


def cmd_bcb_boot(a):
    b = bcb_read(a.bcb)
    i = boot_select(b)
    bcb_write(a.bcb, b)
    if i is None:
        raise Fail("no bootable slot")
    print("boot slot=%s" % SLOTS[i])


def cmd_bcb_commit(a):
    b = bcb_read(a.bcb)
    i = b["booted"]
    if i == BOOTED_NONE or b["slots"][i]["state"] not in (ST_PENDING, ST_GOOD):
        raise Fail("nothing booted to commit")
    s = b["slots"][i]
    s["state"], s["tries"] = ST_GOOD, 0
    b["active"] = i
    b["min_rollback"] = max(b["min_rollback"], s["rbi"])
    bcb_write(a.bcb, b)
    print("committed slot=%s min_rollback=%d" % (SLOTS[i], b["min_rollback"]))


def cmd_keyring_init(a):
    rec = key_record_from_file(a.pubkey, "active")
    write_keyring(a.out, {"schema": KEYRING_SCHEMA, "product": PRODUCT, "keys": [rec]})
    print("keyring %s key_id %s status active" % (a.out, rec["key_id"]))


def cmd_keyring_add(a):
    kr = load_keyring(a.keyring)
    rec = key_record_from_file(a.pubkey, a.status)
    if keyring_find(kr, rec["key_id"]) is not None:
        raise Fail("key %s already in keyring" % rec["key_id"])
    kr["keys"].append(rec)
    write_keyring(a.keyring, kr)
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
    print("rotated: active key_id %s; retired %d key(s)" % (rec["key_id"], retired))


def cmd_keyring_revoke(a):
    kr = load_keyring(a.keyring)
    rec = keyring_find(kr, a.key_id)
    if rec is None:
        raise Fail("key_id %s not found in keyring" % a.key_id)
    rec["status"] = "revoked"
    write_keyring(a.keyring, kr)
    print("revoked key_id %s" % rec["key_id"])


def cmd_keyring_show(a):
    print(json.dumps(keyring_view(load_keyring(a.keyring)), sort_keys=True))


def main(argv=None):
    ap = argparse.ArgumentParser(prog="wozix-sysupdate")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("keygen"); p.add_argument("--out-key", required=True); p.add_argument("--out-pub", required=True)
    p.set_defaults(fn=cmd_keygen)
    p = sub.add_parser("keyring-init")
    p.add_argument("--pubkey", required=True); p.add_argument("--out", required=True)
    p.set_defaults(fn=cmd_keyring_init)
    p = sub.add_parser("keyring-add")
    p.add_argument("--keyring", required=True); p.add_argument("--pubkey", required=True)
    p.add_argument("--status", choices=KEY_STATUSES, default="active")
    p.set_defaults(fn=cmd_keyring_add)
    p = sub.add_parser("keyring-rotate")
    p.add_argument("--keyring", required=True); p.add_argument("--pubkey", required=True)
    p.set_defaults(fn=cmd_keyring_rotate)
    p = sub.add_parser("keyring-revoke")
    p.add_argument("--keyring", required=True); p.add_argument("--key-id", required=True, dest="key_id")
    p.set_defaults(fn=cmd_keyring_revoke)
    p = sub.add_parser("keyring-show")
    p.add_argument("--keyring", required=True)
    p.set_defaults(fn=cmd_keyring_show)
    p = sub.add_parser("pack")
    for k in ("--image", "--slot", "--commit", "--signing-key"):
        p.add_argument(k, required=True)
    p.add_argument("--source-date-epoch", type=int, required=True)
    p.add_argument("--rollback-index", type=int, required=True)
    p.add_argument("--version"); p.add_argument("--out"); p.add_argument("--keyring")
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
        p.set_defaults(fn=fn)
    p = sub.add_parser("bcb-init"); p.add_argument("--out", required=True); p.add_argument("--active", default="A")
    p.set_defaults(fn=cmd_bcb_init)
    for name, fn in (("bcb-show", cmd_bcb_show), ("bcb-boot", cmd_bcb_boot), ("bcb-commit", cmd_bcb_commit)):
        p = sub.add_parser(name); p.add_argument("--bcb", required=True); p.set_defaults(fn=fn)
    a = ap.parse_args(argv)
    try:
        a.fn(a)
    except Fail as exc:
        print("FAIL: %s" % exc, file=sys.stderr)
        return 1
    except OSError as exc:
        print("FAIL: %s" % exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
