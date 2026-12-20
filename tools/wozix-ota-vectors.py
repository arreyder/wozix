#!/usr/bin/env python3
"""wozix-ota-vectors -- deterministic golden OTA vectors + HOST oracle (A2-2192).

The committed vector file ``tests/vectors/wozix-ota/vectors.json`` is a
compact, reproducible interoperability fixture for the wozix signed A/B OTA
contract:

  * one synthetic Ed25519 release test key (seed-derived; test-only);
  * two deterministic 16 MiB image recipes (no 16 MiB blob committed);
  * signed manifest/1 (v1, Drive-4 update) and manifest/2 vectors
    (v1 slot A rbi 1, v2 slot B rbi 2);
  * canonical 512-byte BCB snapshots for the rollback and commit lifecycle;
  * ordered lifecycle steps with expected boot selections/refusals.

Both generation and verification call the canonical ``wozix-sysupdate.py`` /
``wozix-update.py`` rules and the ``wozix-ota-fsm.py`` state machine.  No
crypto, schema or BCB encoding is reimplemented here.

CLI:
    wozix-ota-vectors.py generate --out FILE
    wozix-ota-vectors.py verify   --file FILE

Exit: 0 ok, 1 vector/verification failure, 2 usage.
HOST only: never opens a card, serial device, MAME or Docker.
"""
import argparse
import base64
import hashlib
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def _load(name, filename):
    spec = importlib.util.spec_from_file_location(name, HERE / filename)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


su = _load("wozix_sysupdate", "wozix-sysupdate.py")
up = _load("wozix_update", "wozix-update.py")
fsm = _load("wozix_ota_fsm", "wozix-ota-fsm.py")

VECTOR_SCHEMA = "wozix-ota-vectors/1"
VECTOR_PATH = HERE.parent / "tests" / "vectors" / "wozix-ota" / "vectors.json"
KEY_SEED = "A2-2192-vector-release-key-v1"
IMAGE_SPECS = {
    "v1": {"seed": "A2-2192-vector-image-v1", "slot": "A", "rbi": 1,
           "commit": "1" * 40, "epoch": 1766000000, "version": "1.0-vector"},
    "v2": {"seed": "A2-2192-vector-image-v2", "slot": "B", "rbi": 2,
           "commit": "2" * 40, "epoch": 1766100000, "version": "2.0-vector"},
}
SNAPSHOT_NAMES = ("initA", "stagedB", "boot1B", "boot2B", "boot3B",
                  "rollbackA", "commitB")
TOP_KEYS = {"schema", "product", "note", "key", "images", "manifests",
            "pins", "bcb_snapshots", "lifecycle"}
KEY_KEYS = {"algorithm", "seed", "key_id", "pubkey_der_b64", "pubkey_pem"}
RECIPE_KEYS = {"kind", "seed", "size", "chunk_size"}
IMAGE_KEYS = {"recipe", "sha256"}
MANIFEST_KEYS = {"manifest1_v1", "manifest2_v1A", "manifest2_v2B"}
PIN_KEYS = {"key_id", "manifest1_v1_sha256", "manifest2_v1A_sha256",
            "manifest2_v2B_sha256", "bcb"}
LIFECYCLE_KEYS = {"rollback", "commit"}


class VectorError(Exception):
    pass


def _write_test_key(seed, key_path, pub_path):
    """Write the deterministic test-only PKCS#8 key and derive its public key."""
    seed_bytes = hashlib.sha256(seed.encode("ascii")).digest()
    der = bytes.fromhex("302e020100300506032b657004220420") + seed_bytes
    openssl = os.environ.get("OPENSSL", "openssl")
    pem = subprocess.run([openssl, "pkey", "-inform", "DER", "-outform", "PEM"],
                         input=der, capture_output=True)
    if pem.returncode:
        raise VectorError("openssl pkey DER->PEM failed: %s"
                          % pem.stderr.decode(errors="replace").strip())
    Path(key_path).write_bytes(pem.stdout)
    p = subprocess.run([openssl, "pkey", "-in", str(key_path), "-pubout",
                        "-out", str(pub_path)], capture_output=True)
    if p.returncode:
        raise VectorError("openssl pubout failed: %s"
                          % p.stderr.decode(errors="replace").strip())
    derp = subprocess.run([openssl, "pkey", "-pubin", "-in", str(pub_path),
                           "-outform", "DER"], capture_output=True)
    if derp.returncode:
        raise VectorError("openssl public DER failed: %s"
                          % derp.stderr.decode(errors="replace").strip())
    pub_der = derp.stdout
    if (len(pub_der) != su.ED25519_SPKI_LEN
            or not pub_der.startswith(su.ED25519_SPKI_PREFIX)):
        raise VectorError("derived key is not an Ed25519 SPKI key")
    return {
        "algorithm": "ed25519",
        "seed": seed,
        "key_id": hashlib.sha256(pub_der).hexdigest(),
        "pubkey_der_b64": base64.b64encode(pub_der).decode("ascii"),
        "pubkey_pem": Path(pub_path).read_text(encoding="ascii"),
    }


def _recipe(seed):
    return {"kind": "sha256-block-stream-v1", "seed": seed,
            "size": su.IMAGE_SIZE, "chunk_size": su.CHUNK_SIZE}


def build_image(path, recipe):
    """Materialize a deterministic 16 MiB image from a vector recipe."""
    if not isinstance(recipe, dict) or set(recipe) != RECIPE_KEYS:
        raise VectorError("image recipe has wrong fields")
    if recipe["kind"] != "sha256-block-stream-v1":
        raise VectorError("unsupported image recipe kind %r" % recipe["kind"])
    if not isinstance(recipe["seed"], str) or not recipe["seed"]:
        raise VectorError("image recipe seed must be a non-empty string")
    if recipe["size"] != su.IMAGE_SIZE or recipe["chunk_size"] != su.CHUNK_SIZE:
        raise VectorError("image recipe size/chunk_size mismatch")
    seed = recipe["seed"].encode("ascii")
    blk = b"".join(hashlib.sha256(seed + i.to_bytes(4, "little")).digest()
                   for i in range(su.CHUNK_SIZE // 32))
    tail = blk[32:]
    with open(path, "wb") as fh:
        for c in range(su.NCHUNKS):
            head = hashlib.sha256(seed + b"c" + c.to_bytes(2, "little")).digest()
            fh.write(head + tail)
    return path


def _run_oracle(args):
    p = subprocess.run(args, capture_output=True)
    if p.returncode:
        raise VectorError("oracle command failed (%d): %s"
                          % (p.returncode,
                             p.stderr.decode(errors="replace").strip()[:300]))
    return p


def _pack_manifest(tool, args):
    p = subprocess.run([sys.executable, "-B", str(tool)] + args,
                       capture_output=True)
    if p.returncode:
        raise VectorError("%s pack failed: %s"
                          % (tool.name, p.stderr.decode(errors="replace").strip()))


def _canonical_bytes(mod, obj):
    return mod.canonical(obj) + b"\n"


def generate_vectors():
    """Build the deterministic vector document using canonical tools + FSM."""
    with tempfile.TemporaryDirectory(prefix="a2-2192-vectors.") as td:
        t = Path(td)
        key = _write_test_key(KEY_SEED, t / "release.pem", t / "release.pub")
        images = {}
        for name, spec in IMAGE_SPECS.items():
            img = t / (name + ".hdv")
            build_image(img, _recipe(spec["seed"]))
            whole, _ = su.hash_image(img)
            images[name] = {"recipe": _recipe(spec["seed"]), "sha256": whole}

        m1_path = t / "manifest1_v1.json"
        _pack_manifest(HERE / "wozix-update.py", [
            "pack", "--image", str(t / "v1.hdv"),
            "--commit", IMAGE_SPECS["v1"]["commit"],
            "--source-date-epoch", str(IMAGE_SPECS["v1"]["epoch"]),
            "--version", IMAGE_SPECS["v1"]["version"],
            "--signing-key", str(t / "release.pem"),
            "--out", str(m1_path)])
        m2_paths = {}
        for name, img_name in (("manifest2_v1A", "v1"),
                               ("manifest2_v2B", "v2")):
            spec = IMAGE_SPECS[img_name]
            p = t / (name + ".json")
            _pack_manifest(HERE / "wozix-sysupdate.py", [
                "pack", "--image", str(t / (img_name + ".hdv")),
                "--slot", spec["slot"],
                "--commit", spec["commit"],
                "--source-date-epoch", str(spec["epoch"]),
                "--rollback-index", str(spec["rbi"]),
                "--version", spec["version"],
                "--signing-key", str(t / "release.pem"),
                "--out", str(p)])
            m2_paths[name] = p
        manifests = {
            "manifest1_v1": json.loads(m1_path.read_text(encoding="ascii")),
            "manifest2_v1A": json.loads(m2_paths["manifest2_v1A"].read_text(encoding="ascii")),
            "manifest2_v2B": json.loads(m2_paths["manifest2_v2B"].read_text(encoding="ascii")),
        }

        snapshots = {}
        dev = fsm.Device.initial("A")
        snapshots["initA"] = dev.bcb_hex()
        dev.stage(m2_paths["manifest2_v2B"], t / "v2.hdv", "B",
                  pub=str(t / "release.pub"))
        snapshots["stagedB"] = dev.bcb_hex()
        for label in ("boot1B", "boot2B", "boot3B"):
            ev = dev.boot()
            if ev["selected"] != "B":
                raise VectorError("rollback vector boot expected B, got %r" % ev)
            snapshots[label] = dev.bcb_hex()
        ev = dev.boot()
        if ev["selected"] != "A" or dev.view()["slots"]["B"]["state"] != "bad":
            raise VectorError("rollback vector did not fall back to A with B bad")
        snapshots["rollbackA"] = dev.bcb_hex()

        dev = fsm.Device.initial("A")
        dev.stage(m2_paths["manifest2_v2B"], t / "v2.hdv", "B",
                  pub=str(t / "release.pub"))
        if dev.boot()["selected"] != "B":
            raise VectorError("commit vector boot expected B")
        dev.commit()
        snapshots["commitB"] = dev.bcb_hex()
        before = dev.bcb_hex()
        try:
            dev.stage(m2_paths["manifest2_v1A"], t / "v1.hdv", "A",
                      pub=str(t / "release.pub"))
            raise VectorError("rollback vector stage unexpectedly succeeded")
        except fsm.FsmError as exc:
            if "rollback refused" not in str(exc):
                raise VectorError("unexpected refusal: %s" % exc)
        if dev.bcb_hex() != before:
            raise VectorError("refused stage mutated the BCB")

        lifecycle = {
            "rollback": [
                {"op": "init", "active": "A", "bcb": "initA"},
                {"op": "stage", "slot": "B", "manifest": "manifest2_v2B",
                 "image": "v2", "expect": "ok", "bcb": "stagedB"},
                {"op": "boot", "expect": "B", "bcb": "boot1B"},
                {"op": "boot", "expect": "B", "bcb": "boot2B"},
                {"op": "boot", "expect": "B", "bcb": "boot3B"},
                {"op": "boot", "expect": "A", "bcb": "rollbackA"},
            ],
            "commit": [
                {"op": "init", "active": "A", "bcb": "initA"},
                {"op": "stage", "slot": "B", "manifest": "manifest2_v2B",
                 "image": "v2", "expect": "ok", "bcb": "stagedB"},
                {"op": "boot", "expect": "B", "bcb": "boot1B"},
                {"op": "commit", "expect": "ok", "bcb": "commitB"},
                {"op": "stage", "slot": "A", "manifest": "manifest2_v1A",
                 "image": "v1", "expect": "refused",
                 "error_contains": "rollback refused", "bcb": "commitB"},
                {"op": "boot", "expect": "B", "bcb": "commitB"},
            ],
        }
        pins = {
            "key_id": key["key_id"],
            "manifest1_v1_sha256": hashlib.sha256(m1_path.read_bytes()).hexdigest(),
            "manifest2_v1A_sha256": hashlib.sha256(m2_paths["manifest2_v1A"].read_bytes()).hexdigest(),
            "manifest2_v2B_sha256": hashlib.sha256(m2_paths["manifest2_v2B"].read_bytes()).hexdigest(),
            "bcb": {name: hashlib.sha256(bytes.fromhex(hexs)).hexdigest()
                    for name, hexs in snapshots.items()},
        }
        return {
            "schema": VECTOR_SCHEMA,
            "product": su.PRODUCT,
            "note": ("Synthetic deterministic test vectors for A2-2192; "
                     "seed-derived test-only key, never use for releases."),
            "key": key,
            "images": images,
            "manifests": manifests,
            "pins": pins,
            "bcb_snapshots": snapshots,
            "lifecycle": lifecycle,
        }


def _require_closed(obj, keys, where):
    if not isinstance(obj, dict):
        raise VectorError("%s is not an object" % where)
    extra = set(obj) - keys
    missing = keys - set(obj)
    if extra:
        raise VectorError("%s has unknown keys %s" % (where, sorted(extra)))
    if missing:
        raise VectorError("%s missing keys %s" % (where, sorted(missing)))


def _require_fields(obj, required, optional, where):
    if not isinstance(obj, dict):
        raise VectorError("%s is not an object" % where)
    allowed = set(required) | set(optional)
    extra = set(obj) - allowed
    missing = set(required) - set(obj)
    if extra:
        raise VectorError("%s has unknown keys %s" % (where, sorted(extra)))
    if missing:
        raise VectorError("%s missing keys %s" % (where, sorted(missing)))


def _verify_key(key, tmp):
    _require_closed(key, KEY_KEYS, "key")
    if key["algorithm"] != "ed25519":
        raise VectorError("key.algorithm must be ed25519")
    if not isinstance(key["seed"], str) or not key["seed"]:
        raise VectorError("key.seed must be a non-empty string")
    if not isinstance(key["key_id"], str) or not su.SHA_RE.match(key["key_id"]):
        raise VectorError("key.key_id must be 64 lowercase hex")
    try:
        der = base64.b64decode(key["pubkey_der_b64"], validate=True)
    except Exception:
        raise VectorError("key.pubkey_der_b64 is not valid base64")
    if len(der) != su.ED25519_SPKI_LEN or not der.startswith(su.ED25519_SPKI_PREFIX):
        raise VectorError("key.pubkey_der_b64 is not Ed25519 SPKI DER")
    if hashlib.sha256(der).hexdigest() != key["key_id"]:
        raise VectorError("key.key_id does not match public DER")
    # The committed PEM must encode the same DER; the test seed must derive it.
    pub_pem = tmp / "vector-release.pub"
    pub_pem.write_text(key["pubkey_pem"], encoding="ascii")
    p = _run_oracle([os.environ.get("OPENSSL", "openssl"), "pkey", "-pubin",
                     "-in", str(pub_pem), "-outform", "DER"])
    if p.stdout != der:
        raise VectorError("key.pubkey_pem does not match pubkey_der_b64")
    key_path = tmp / "vector-release.pem"
    derived = _write_test_key(key["seed"], key_path, tmp / "derived.pub")
    if (derived["key_id"] != key["key_id"]
            or derived["pubkey_der_b64"] != key["pubkey_der_b64"]):
        raise VectorError("key.seed does not derive the pinned public key")
    return pub_pem, key_path


def verify_vectors(vec):
    """Verify all manifests, BCB snapshots, lifecycle steps and key pins."""
    _require_closed(vec, TOP_KEYS, "vector document")
    if vec["schema"] != VECTOR_SCHEMA or vec["product"] != su.PRODUCT:
        raise VectorError("vector schema/product mismatch")
    if not isinstance(vec["note"], str):
        raise VectorError("vector note must be a string")
    summary = {"images": 0, "manifests": 0, "bcb_snapshots": 0,
               "lifecycle_steps": 0}
    with tempfile.TemporaryDirectory(prefix="a2-2192-verify.") as td:
        t = Path(td)
        pub_pem, _ = _verify_key(vec["key"], t)
        key_id = vec["key"]["key_id"]

        # Images: regenerate from recipes and check the pinned whole digest.
        _require_closed(vec["images"], set(IMAGE_SPECS), "images")
        img_paths = {}
        for name in IMAGE_SPECS:
            spec = vec["images"][name]
            _require_closed(spec, IMAGE_KEYS, "images.%s" % name)
            img = t / (name + ".hdv")
            build_image(img, spec["recipe"])
            whole, _ = su.hash_image(img)
            if whole != spec["sha256"]:
                raise VectorError("images.%s.sha256 mismatch" % name)
            img_paths[name] = img
            summary["images"] += 1

        # Manifests: closed schema + signature + image digests + byte pins.
        manifests = vec["manifests"]
        _require_closed(manifests, MANIFEST_KEYS, "manifests")
        m1 = manifests["manifest1_v1"]
        try:
            up.validate_manifest(m1)
        except up.Fail as exc:
            raise VectorError("manifest1_v1 invalid: %s" % exc)
        if m1["target"] != {"unit": up.TARGET_UNIT, "device": up.TARGET_DEVICE}:
            raise VectorError("manifest1_v1 target mismatch")
        if m1["image"]["sha256"] != vec["images"]["v1"]["sha256"]:
            raise VectorError("manifest1_v1 image digest does not match v1 recipe")
        if m1.get("signature", {}).get("key_id") != key_id:
            raise VectorError("manifest1_v1 is not signed by the vector key")
        m1_path = t / "manifest1_v1.json"
        m1_path.write_bytes(_canonical_bytes(up, m1))
        _run_oracle([sys.executable, "-B", str(HERE / "wozix-update.py"),
                     "verify", "--manifest", str(m1_path),
                     "--image", str(img_paths["v1"]),
                     "--pubkey", str(pub_pem)])
        summary["manifests"] += 1

        manifest_paths = {"manifest1_v1": m1_path}
        m2_paths = {}
        m2_slots = {"manifest2_v1A": "A", "manifest2_v2B": "B"}
        m2_images = {"manifest2_v1A": "v1", "manifest2_v2B": "v2"}
        for name in ("manifest2_v1A", "manifest2_v2B"):
            m = manifests[name]
            try:
                su.validate_schema(m)
            except su.Fail as exc:
                raise VectorError("%s invalid: %s" % (name, exc))
            if m["target"]["slot"] != m2_slots[name]:
                raise VectorError("%s slot mismatch" % name)
            if m["signature"]["key_id"] != key_id:
                raise VectorError("%s is not signed by the vector key" % name)
            if m["image"]["sha256"] != vec["images"][m2_images[name]]["sha256"]:
                raise VectorError("%s image digest does not match recipe" % name)
            p = t / (name + ".json")
            p.write_bytes(_canonical_bytes(su, m))
            try:
                su.verify_manifest(m, str(img_paths[m2_images[name]]),
                                   m2_slots[name], pub=str(pub_pem))
            except su.Fail as exc:
                raise VectorError("%s verification failed: %s" % (name, exc))
            m2_paths[name] = p
            manifest_paths[name] = p
            summary["manifests"] += 1

        pins = vec["pins"]
        _require_closed(pins, PIN_KEYS, "pins")
        if pins["key_id"] != key_id:
            raise VectorError("pins.key_id mismatch")
        for pin_name, actual in (
                ("manifest1_v1_sha256", _canonical_bytes(up, m1)),
                ("manifest2_v1A_sha256", _canonical_bytes(su, manifests["manifest2_v1A"])),
                ("manifest2_v2B_sha256", _canonical_bytes(su, manifests["manifest2_v2B"]))):
            if hashlib.sha256(actual).hexdigest() != pins[pin_name]:
                raise VectorError("pins.%s mismatch" % pin_name)

        snaps = vec["bcb_snapshots"]
        _require_closed(snaps, set(SNAPSHOT_NAMES), "bcb_snapshots")
        _require_closed(pins["bcb"], set(SNAPSHOT_NAMES), "pins.bcb")
        snap_bytes = {}
        for name in SNAPSHOT_NAMES:
            rawhex = snaps[name]
            if not isinstance(rawhex, str) or len(rawhex) != su.BCB_SIZE * 2:
                raise VectorError("BCB snapshot %s must be 512-byte hex" % name)
            try:
                raw = bytes.fromhex(rawhex)
                b = su.bcb_unpack(raw)
            except (ValueError, su.Fail) as exc:
                raise VectorError("BCB snapshot %s invalid: %s" % (name, exc))
            if su.bcb_pack(b) != raw:
                raise VectorError("BCB snapshot %s does not round-trip" % name)
            if hashlib.sha256(raw).hexdigest() != pins["bcb"][name]:
                raise VectorError("BCB snapshot %s pin mismatch" % name)
            snap_bytes[name] = raw
            summary["bcb_snapshots"] += 1
        rb = su.bcb_unpack(snap_bytes["rollbackA"])
        if not (rb["active"] == 0 and rb["booted"] == 0
                and rb["slots"][1]["state"] == su.ST_BAD
                and rb["slots"][0]["state"] == su.ST_GOOD):
            raise VectorError("rollbackA snapshot does not capture B bad/A good")
        cb = su.bcb_unpack(snap_bytes["commitB"])
        if not (cb["active"] == 1 and cb["booted"] == 1
                and cb["min_rollback"] == 2
                and cb["slots"][1]["state"] == su.ST_GOOD
                and cb["slots"][1]["rbi"] == 2):
            raise VectorError("commitB snapshot does not capture B active/min 2")

        # Replay lifecycle sequences through the FSM against the snapshots.
        life = vec["lifecycle"]
        _require_closed(life, LIFECYCLE_KEYS, "lifecycle")
        for seq_name in ("rollback", "commit"):
            steps = life[seq_name]
            if not isinstance(steps, list) or not steps:
                raise VectorError("lifecycle.%s must be a non-empty list" % seq_name)
            dev = None
            for n, st in enumerate(steps):
                where = "lifecycle.%s[%d]" % (seq_name, n)
                if not isinstance(st, dict):
                    raise VectorError("%s is not an object" % where)
                op = st.get("op")
                if op == "init":
                    _require_fields(st, {"op", "active", "bcb"}, set(), where)
                    if dev is not None:
                        raise VectorError("%s duplicate init" % where)
                    try:
                        dev = fsm.Device.initial(st["active"])
                    except fsm.FsmError as exc:
                        raise VectorError("%s: %s" % (where, exc))
                    if not isinstance(st["bcb"], str) or st["bcb"] not in snaps:
                        raise VectorError("%s unknown BCB snapshot %r" % (where, st["bcb"]))
                    if dev.bcb_hex() != snaps[st["bcb"]]:
                        raise VectorError("%s BCB snapshot mismatch" % where)
                else:
                    if dev is None:
                        raise VectorError("%s before init" % where)
                    if op == "stage":
                        _require_fields(st, {"op", "slot", "manifest", "image",
                                             "expect", "bcb"},
                                        {"error_contains"}, where)
                        if st["manifest"] not in manifests or st["image"] not in img_paths:
                            raise VectorError("%s unknown manifest/image" % where)
                        try:
                            dev.stage(manifest_paths[st["manifest"]],
                                      img_paths[st["image"]], st["slot"],
                                      pub=str(pub_pem))
                            actual = "ok"
                        except fsm.FsmError as exc:
                            actual = "refused"
                            if ("error_contains" in st
                                    and st["error_contains"] not in str(exc)):
                                raise VectorError("%s error text mismatch: %s"
                                                  % (where, exc))
                        if actual != st["expect"]:
                            raise VectorError("%s expected %s, got %s"
                                              % (where, st["expect"], actual))
                    elif op == "boot":
                        _require_fields(st, {"op", "expect", "bcb"}, set(), where)
                        ev = dev.boot()
                        actual = ev["selected"] if ev["selected"] is not None else "recovery"
                        if actual != st["expect"]:
                            raise VectorError("%s expected boot %s, got %s"
                                              % (where, st["expect"], actual))
                    elif op == "commit":
                        _require_fields(st, {"op", "expect", "bcb"},
                                        {"error_contains"}, where)
                        try:
                            dev.commit()
                            actual = "ok"
                        except fsm.FsmError as exc:
                            actual = "refused"
                            if ("error_contains" in st
                                    and st["error_contains"] not in str(exc)):
                                raise VectorError("%s error text mismatch: %s"
                                                  % (where, exc))
                        if actual != st["expect"]:
                            raise VectorError("%s expected commit %s, got %s"
                                              % (where, st["expect"], actual))
                    else:
                        raise VectorError("%s unknown op %r" % (where, op))
                    if not isinstance(st["bcb"], str) or st["bcb"] not in snaps:
                        raise VectorError("%s unknown BCB snapshot %r" % (where, st["bcb"]))
                    if dev.bcb_hex() != snaps[st["bcb"]]:
                        raise VectorError("%s BCB snapshot mismatch" % where)
                    inv = dev.invariants()
                    if inv:
                        raise VectorError("%s invariants violated: %s" % (where, inv))
                summary["lifecycle_steps"] += 1
    return summary


def _dump(vec):
    return (json.dumps(vec, sort_keys=True, separators=(",", ":"),
                       ensure_ascii=True) + "\n").encode("ascii")


def main(argv=None):
    ap = argparse.ArgumentParser(prog="wozix-ota-vectors")
    sub = ap.add_subparsers(dest="cmd", required=True)
    gp = sub.add_parser("generate", help="regenerate the deterministic vector file")
    gp.add_argument("--out", required=True)
    vp = sub.add_parser("verify", help="verify vectors with canonical tools + FSM")
    vp.add_argument("--file", required=True)
    a = ap.parse_args(argv)
    try:
        if a.cmd == "generate":
            vec = generate_vectors()
            # Round-trip our own generator through the independent verifier.
            summary = verify_vectors(vec)
            payload = _dump(vec)
            Path(a.out).parent.mkdir(parents=True, exist_ok=True)
            tmp = a.out + ".new"
            with open(tmp, "wb") as fh:
                fh.write(payload)
            os.replace(tmp, a.out)
            print("wozix-ota-vectors: generated %s (%d bytes, sha256 %s) "
                  "images=%d manifests=%d bcb_snapshots=%d lifecycle_steps=%d"
                  % (a.out, len(payload), hashlib.sha256(payload).hexdigest(),
                     summary["images"], summary["manifests"],
                     summary["bcb_snapshots"], summary["lifecycle_steps"]))
            return 0
        raw = Path(a.file).read_bytes()
        try:
            vec = json.loads(raw.decode("ascii"))
        except (UnicodeDecodeError, ValueError) as exc:
            raise VectorError("vector file is not valid JSON: %s" % exc)
        summary = verify_vectors(vec)
        print("wozix-ota-vectors: PASS file_sha256=%s images=%d manifests=%d "
              "bcb_snapshots=%d lifecycle_steps=%d"
              % (hashlib.sha256(raw).hexdigest(), summary["images"],
                 summary["manifests"], summary["bcb_snapshots"],
                 summary["lifecycle_steps"]))
        return 0
    except (OSError, VectorError, su.Fail, up.Fail, fsm.FsmError) as exc:
        print("wozix-ota-vectors: FAIL: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
