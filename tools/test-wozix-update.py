#!/usr/bin/env python3
"""Deterministic pure-HOST unit/CLI tests for tools/wozix-update.py (A2-2241).

Covers both host contracts exposed by wozix-update.py:
  * manifest/1 signed Drive-4 release manifests (pack/verify/diff);
  * signed A/B manifest/2 slot packages via --slot/--rollback-index/--keyring,
    including fail-closed negative signature, hash, wrong-slot and BCB
    rollback/active-slot cases (delegated to canonical wozix-sysupdate.py).

Deterministic 16 MiB synthetic images and seeded Ed25519 keys live under one
auto-cleaned TemporaryDirectory. HOST only: 0 MAME boots, 0 Docker, no serial
device, card write or network. Exit 0 iff every test passes.
"""
import base64
import copy
import hashlib
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "wozix-update.py")
SYSUPDATE = os.path.join(HERE, "wozix-sysupdate.py")
SCHEMA1 = "wozix-update/manifest/1"
SCHEMA2 = "wozix-sysupdate/manifest/2"
COMMIT = "1234567890abcdef1234567890abcdef12345678"
EPOCH = "1766000000"
SIZE = 16_777_216
CHUNK_SIZE = 65_536
OPENSSL = shutil.which(os.environ.get("OPENSSL", "openssl"))

_spec = importlib.util.spec_from_file_location("wozix_update_mod", TOOL)
wu = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(wu)


def run(args, tool=TOOL):
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    return subprocess.run([sys.executable, "-I", "-B", tool] + list(args),
                          capture_output=True, text=True, env=env)


def run_bytes(args, tool=TOOL):
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    return subprocess.run([sys.executable, "-I", "-B", tool] + list(args),
                          capture_output=True, env=env)


def read_bytes(path):
    with open(path, "rb") as fh:
        return fh.read()


def read_json(path):
    with open(path, "r") as fh:
        return json.load(fh)


def mkkey(seed_text, path):
    """Create a deterministic Ed25519 keypair; return (private, public)."""
    seed = hashlib.sha256(seed_text.encode()).digest()
    der = bytes.fromhex("302e020100300506032b657004220420") + seed
    p = subprocess.run([OPENSSL, "pkey", "-inform", "DER", "-outform", "PEM"],
                       input=der, check=True, capture_output=True)
    with open(path, "wb") as fh:
        fh.write(p.stdout)
    pub = path + ".pub"
    subprocess.run([OPENSSL, "pkey", "-in", path, "-pubout", "-out", pub],
                   check=True, capture_output=True)
    return path, pub


def key_id(pub):
    p = subprocess.run([OPENSSL, "pkey", "-pubin", "-in", pub, "-outform", "DER"],
                       check=True, capture_output=True)
    return hashlib.sha256(p.stdout).hexdigest()


def make_image(path, label):
    with open(path, "wb") as fh:
        for i in range(SIZE // CHUNK_SIZE):
            fh.write(hashlib.sha256(("%s-%d" % (label, i)).encode()).digest() * 2048)


def mutate_two_chunks(path):
    with open(path, "r+b") as fh:
        for offset in (1000, 70_000):
            fh.seek(offset)
            old = fh.read(1)[0]
            fh.seek(offset)
            fh.write(bytes([old ^ 0xFF]))


def re_sign_manifest(manifest, key_path, pub_path, out_path):
    """Mutate a signed manifest body, re-sign it, and write canonical bytes."""
    manifest = copy.deepcopy(manifest)
    manifest["signature"]["key_id"] = key_id(pub_path)
    payload = wu.sign_payload(manifest)
    with tempfile.TemporaryDirectory(prefix="a2-2241-sign-") as d:
        inp, outp = os.path.join(d, "in"), os.path.join(d, "sig")
        with open(inp, "wb") as fh:
            fh.write(payload)
        subprocess.run([OPENSSL, "pkeyutl", "-sign", "-rawin", "-inkey", key_path,
                        "-in", inp, "-out", outp], check=True, capture_output=True)
        with open(outp, "rb") as fh:
            sig = fh.read()
    manifest["signature"]["value"] = base64.b64encode(sig).decode("ascii")
    with open(out_path, "wb") as fh:
        fh.write(wu.canonical(manifest) + b"\n")
    return out_path


def valid_v1():
    return {
        "schema": SCHEMA1,
        "product": wu.PRODUCT,
        "release": {"commit": COMMIT, "source_date_epoch": int(EPOCH), "version": "1.0"},
        "target": {"unit": 4, "device": "drive4"},
        "image": {"name": "wozix.hdv", "size": SIZE, "sha256": "ab" * 32},
        "chunk_size": CHUNK_SIZE,
        "chunks": [{"index": i, "offset": i * CHUNK_SIZE, "size": CHUNK_SIZE,
                    "sha256": "cd" * 32} for i in range(SIZE // CHUNK_SIZE)],
        "signature": {"alg": "ed25519", "key_id": "ef" * 32,
                      "value": base64.b64encode(b"\0" * 64).decode("ascii")},
    }


def valid_v2(manifest_chunks=None):
    return {
        "schema": SCHEMA2,
        "product": wu.PRODUCT,
        "release": {"commit": COMMIT, "source_date_epoch": int(EPOCH),
                    "rollback_index": 3, "version": "2.0"},
        "target": {"device": "drive4", "slot": "B"},
        "image": {"size": SIZE, "sha256": "ab" * 32},
        "chunk_size": CHUNK_SIZE,
        "chunks": list(manifest_chunks or ["cd" * 32] * (SIZE // CHUNK_SIZE)),
        "signature": {"alg": "ed25519", "key_id": "ef" * 32,
                      "value": base64.b64encode(b"\0" * 64).decode("ascii")},
    }


def setUpModule():
    if not OPENSSL:
        raise RuntimeError("openssl is required for wozix-update Ed25519 host tests")


class PureHostUnitTests(unittest.TestCase):
    def test_canonical_and_sign_payload_exclude_signature_only(self):
        a = {"x": 1, "y": [1, 2]}
        b = {"y": [1, 2], "x": 1}
        self.assertEqual(wu.canonical(a), wu.canonical(b))
        self.assertEqual(wu.canonical({"x": 1}), b'{"x":1}')
        m = valid_v1()
        body = json.loads(wu.sign_payload(m))
        self.assertNotIn("signature", body)
        self.assertEqual(set(body), set(m) - {"signature"})
        m2 = copy.deepcopy(m)
        m2["signature"]["value"] = base64.b64encode(b"\xff" * 64).decode("ascii")
        self.assertEqual(wu.sign_payload(m), wu.sign_payload(m2))

    def test_validate_manifest_closed_schema_and_unit1(self):
        m = valid_v1()
        wu.validate_manifest(m)
        m = valid_v1(); m["extra"] = 1
        with self.assertRaises(wu.Fail) as cm:
            wu.validate_manifest(m)
        self.assertIn("unknown", str(cm.exception))
        m = valid_v1(); del m["image"]
        with self.assertRaises(wu.Fail) as cm:
            wu.validate_manifest(m)
        self.assertIn("missing", str(cm.exception))
        m = valid_v1(); m["target"]["unit"] = 1
        with self.assertRaises(wu.Fail) as cm:
            wu.validate_manifest(m)
        self.assertIn("A2BENCH", str(cm.exception))
        m = valid_v1(); m["chunks"][5]["offset"] += 1
        with self.assertRaises(wu.Fail) as cm:
            wu.validate_manifest(m)
        self.assertIn("offset", str(cm.exception))
        m = valid_v1(); m["image"]["sha256"] = "AB" * 32
        with self.assertRaises(wu.Fail):
            wu.validate_manifest(m)
        m = valid_v1(); m["signature"]["value"] = "!!!not-base64!!!"
        with self.assertRaises(wu.Fail):
            wu.validate_manifest(m)

    def test_validate_manifest_strict_types_anchors_and_signature(self):
        cases = [
            ("size_float", lambda m: m["image"].__setitem__("size", float(SIZE)),
             "image.size"),
            ("chunk_size_float", lambda m: m.__setitem__("chunk_size", float(CHUNK_SIZE)),
             "chunk_size"),
            ("commit_int", lambda m: m["release"].__setitem__("commit", int("1" * 40)),
             "commit"),
            ("commit_newline", lambda m: m["release"].__setitem__("commit", COMMIT + "\n"),
             "commit"),
            ("epoch_bool", lambda m: m["release"].__setitem__("source_date_epoch", True),
             "source_date_epoch"),
            ("sha_newline", lambda m: m["image"].__setitem__("sha256", "ab" * 32 + "\n"),
             "sha256"),
            ("chunk_index_bool", lambda m: m["chunks"][1].__setitem__("index", True),
             "index"),
            ("chunk_offset_bool", lambda m: m["chunks"][0].__setitem__("offset", False),
             "offset"),
            ("chunk_size_float", lambda m: m["chunks"][0].__setitem__("size", float(CHUNK_SIZE)),
             "size"),
            ("key_id_int", lambda m: m["signature"].__setitem__("key_id", int("1" * 64)),
             "signature.key_id"),
            ("key_id_newline", lambda m: m["signature"].__setitem__("key_id", "ef" * 32 + "\n"),
             "signature.key_id"),
            ("sig_value_int", lambda m: m["signature"].__setitem__("value", 5),
             "signature.value"),
            ("sig_value_short", lambda m: m["signature"].__setitem__(
                "value", base64.b64encode(b"\0" * 3).decode()), "signature.value"),
        ]
        for label, mutate, frag in cases:
            m = valid_v1()
            mutate(m)
            with self.subTest(label=label):
                with self.assertRaises(wu.Fail) as cm:
                    wu.validate_manifest(m)
                self.assertIn(frag, str(cm.exception))

    def test_signature_value_must_be_canonical_base64(self):
        m = valid_v1()
        value = m["signature"]["value"]
        noncanonical = value[:-3] + "B=="
        self.assertEqual(base64.b64decode(noncanonical, validate=True),
                         base64.b64decode(value, validate=True))
        m["signature"]["value"] = noncanonical
        with self.assertRaises(wu.Fail) as cm:
            wu.validate_manifest(m)
        self.assertIn("canonical base64", str(cm.exception))

    def test_atomic_write_helper_and_size_bounds(self):
        with tempfile.TemporaryDirectory(prefix="a2-2484-atomic-") as d:
            path = os.path.join(d, "out.json")
            wu._atomic_write_bytes(path, b"one")
            self.assertEqual(read_bytes(path), b"one")
            self.assertEqual(os.stat(path).st_mode & 0o777, 0o644)
            victim = os.path.join(d, "victim")
            with open(victim, "wb") as fh:
                fh.write(b"safe")
            link = os.path.join(d, "link.json")
            os.symlink(victim, link)
            wu._atomic_write_bytes(link, b"two")
            self.assertEqual(read_bytes(victim), b"safe")
            self.assertFalse(os.path.islink(link))
            self.assertEqual(read_bytes(link), b"two")
            real_replace = wu.os.replace

            def refuse(src, dst):
                raise OSError("simulated rename failure")

            wu.os.replace = refuse
            try:
                with self.assertRaises(OSError):
                    wu._atomic_write_bytes(path, b"three")
            finally:
                wu.os.replace = real_replace
            self.assertEqual(read_bytes(path), b"one")
            self.assertEqual([n for n in os.listdir(d) if n.endswith(".tmp")], [])
            huge = os.path.join(d, "huge.json")
            with open(huge, "wb") as fh:
                fh.write(b" " * (wu.MAX_MANIFEST_BYTES + 1))
            with self.assertRaises(wu.Fail) as cm:
                wu._load_json_manifest(huge)
            self.assertIn("exceeds", str(cm.exception))

    def test_load_manifest_rejects_duplicate_and_nonfinite_json(self):
        raw = wu.canonical(valid_v1()).decode("ascii")
        cases = [
            ("dup", raw.replace('"product":"wozix"',
                                '"product":"wozix","product":"wozix"', 1),
             "duplicate JSON key"),
            ("nan", raw.replace('"source_date_epoch":1766000000',
                                '"source_date_epoch":NaN', 1),
             "non-finite JSON constant"),
        ]
        with tempfile.TemporaryDirectory(prefix="a2-2398-json-") as d:
            for label, text, frag in cases:
                path = os.path.join(d, label + ".json")
                with open(path, "w", encoding="ascii") as fh:
                    fh.write(text)
                with self.subTest(label=label):
                    with self.assertRaises(wu.Fail) as cm:
                        wu._load_json_manifest(path)
                    self.assertIn(frag, str(cm.exception))

    def test_sha256_and_chunk_hashes_direct(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-unit-") as d:
            path = os.path.join(d, "small.bin")
            first = b"A" * CHUNK_SIZE
            second = b"B" * CHUNK_SIZE
            with open(path, "wb") as fh:
                fh.write(first + second)
            self.assertEqual(wu.sha256_file(path), hashlib.sha256(first + second).hexdigest())
            chunks = wu.chunk_hashes(path, len(first + second), CHUNK_SIZE)
            self.assertEqual([c["index"] for c in chunks], [0, 1])
            self.assertEqual([c["offset"] for c in chunks], [0, CHUNK_SIZE])
            self.assertEqual([c["size"] for c in chunks], [CHUNK_SIZE, CHUNK_SIZE])
            self.assertEqual(chunks[0]["sha256"], hashlib.sha256(first).hexdigest())
            with open(path, "r+b") as fh:
                fh.truncate(len(first + second) - 1)
            with self.assertRaises(wu.Fail) as cm:
                wu.chunk_hashes(path, len(first + second), CHUNK_SIZE)
            self.assertIn("truncated inside chunk", str(cm.exception))

    def test_manifest_chunks_normalizes_both_schemas(self):
        m1 = valid_v1()
        cs, size, chunks = wu.manifest_chunks(m1)
        self.assertEqual((cs, size), (CHUNK_SIZE, SIZE))
        self.assertEqual(chunks, ["cd" * 32] * (SIZE // CHUNK_SIZE))
        m2 = valid_v2()
        cs2, size2, chunks2 = wu.manifest_chunks(m2)
        self.assertEqual((cs2, size2), (CHUNK_SIZE, SIZE))
        self.assertEqual(chunks2, chunks)
        bad = valid_v2()
        bad["target"]["device"] = "unit1"
        with self.assertRaises(wu.Fail) as cm:
            wu.manifest_chunks(bad)
        self.assertIn("drive4", str(cm.exception))

    def test_explicit_bounds_constants_and_manifest_limits(self):
        self.assertEqual(wu.MAX_EPOCH, 2 ** 32)
        self.assertEqual(wu.MAX_VERSION_CHARS, 128)
        self.assertEqual(wu.MAX_NAME_CHARS, 255)
        self.assertEqual(wu.MAX_ERROR_CHARS, 512)
        self.assertEqual(wu.MAX_KEY_FILE_BYTES, 64 * 1024)

        m = valid_v1()
        m["release"]["source_date_epoch"] = wu.MAX_EPOCH - 1
        m["release"]["version"] = "v" * wu.MAX_VERSION_CHARS
        m["image"]["name"] = "n" * wu.MAX_NAME_CHARS
        wu.validate_manifest(m)

        for mutate, frag in (
            (lambda d: d["release"].__setitem__(
                "source_date_epoch", wu.MAX_EPOCH), "source_date_epoch"),
            (lambda d: d["release"].__setitem__("source_date_epoch", -1),
             "source_date_epoch"),
            (lambda d: d["release"].__setitem__(
                "version", "v" * (wu.MAX_VERSION_CHARS + 1)), "version"),
            (lambda d: d["image"].__setitem__(
                "name", "n" * (wu.MAX_NAME_CHARS + 1)), "image.name"),
            (lambda d: d.__setitem__("schema", "s" * 5000), "schema"),
            (lambda d: d.__setitem__("x" * 3000, 1), "unknown"),
            (lambda d: d["target"].__setitem__("unit", 10 ** 1000),
             "target.unit"),
        ):
            bad = valid_v1()
            mutate(bad)
            with self.assertRaises(wu.Fail) as cm:
                wu.validate_manifest(bad)
            self.assertIn(frag, str(cm.exception))
            self.assertLessEqual(len(str(cm.exception)), wu.MAX_ERROR_CHARS + 16)

        shortened = wu._short_text("E" * 5000)
        self.assertLessEqual(len(shortened), wu.MAX_ERROR_CHARS + 16)
        self.assertGreaterEqual(len(shortened), wu.MAX_ERROR_CHARS)
        self.assertIn("truncated", shortened)
        self.assertLessEqual(len(wu._short_repr(10 ** 5000)), 80)

    def test_emit_error_bounds_json_and_text_diagnostics(self):
        import contextlib
        import io

        for json_mode in (False, True):
            args = type("Args", (), {"json": json_mode})()
            buf = io.StringIO()
            with contextlib.redirect_stderr(buf):
                wu.emit_error(wu.Fail("E" * 5000), args)
            text = buf.getvalue()
            self.assertNotIn("E" * 600, text)
            self.assertLessEqual(len(text.encode("ascii")), 1024)
            if json_mode:
                doc = json.loads(text)
                self.assertEqual(set(doc), {"error", "error_type"})
                self.assertLessEqual(len(doc["error"]),
                                     wu.MAX_ERROR_CHARS + 16)


class AssetTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls._td = tempfile.TemporaryDirectory(prefix="a2-2241-wozix-update-")
        d = cls._td.name
        cls.img = os.path.join(d, "old.hdv")
        cls.img2 = os.path.join(d, "new.hdv")
        make_image(cls.img, "a2-2241-old")
        shutil.copyfile(cls.img, cls.img2)
        mutate_two_chunks(cls.img2)
        cls.rel, cls.rel_pub = mkkey("a2-2241-release", os.path.join(d, "rel.pem"))
        cls.evil, cls.evil_pub = mkkey("a2-2241-attacker", os.path.join(d, "evil.pem"))
        cls.next_key, cls.next_pub = mkkey("a2-2241-next", os.path.join(d, "next.pem"))

    @classmethod
    def tearDownClass(cls):
        cls._td.cleanup()
        super().tearDownClass()

    def pack1(self, out=None, image=None, key=None, extra=()):
        args = ["pack", "--image", image or self.img, "--commit", COMMIT,
                "--source-date-epoch", EPOCH]
        if key:
            args += ["--signing-key", key]
        if out:
            args += ["--out", out]
        return run(args + list(extra))

    def pack2(self, out=None, slot="B", rbi=3, image=None, key=None,
              version="2.0", extra=()):
        args = ["pack", "--image", image or self.img, "--commit", COMMIT,
                "--source-date-epoch", EPOCH, "--slot", slot,
                "--rollback-index", str(rbi)]
        if key:
            args += ["--signing-key", key]
        if version:
            args += ["--version", version]
        if out:
            args += ["--out", out]
        return run(args + list(extra))

    def verify2(self, manifest, slot="B", pub=None, keyring=None, bcb=None, extra=()):
        args = ["verify", "--manifest", manifest, "--image", self.img]
        if slot is not None:
            args += ["--slot", slot]
        if pub:
            args += ["--pubkey", pub]
        if keyring:
            args += ["--keyring", keyring]
        if bcb:
            args += ["--bcb", bcb]
        return run(args + list(extra))


class ManifestV1CliTests(AssetTestCase):
    def test_pack_verify_diff_deterministic_and_unsigned_policy(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-v1-") as d:
            m1, m1b = os.path.join(d, "m1.json"), os.path.join(d, "m1b.json")
            self.assertEqual(self.pack1(m1, key=self.rel).returncode, 0)
            self.assertEqual(self.pack1(m1b, key=self.rel).returncode, 0)
            raw = read_bytes(m1)
            self.assertEqual(raw, read_bytes(m1b))
            doc = json.loads(raw)
            self.assertEqual(doc["schema"], SCHEMA1)
            self.assertEqual(doc["target"], {"unit": 4, "device": "drive4"})
            self.assertEqual(len(doc["chunks"]), 256)
            self.assertEqual(doc["signature"]["key_id"], key_id(self.rel_pub))
            p = run_bytes(["pack", "--image", self.img, "--commit", COMMIT,
                           "--source-date-epoch", EPOCH, "--signing-key", self.rel])
            self.assertEqual(p.returncode, 0)
            self.assertEqual(p.stdout, raw)

            v1 = run(["verify", "--manifest", m1, "--image", self.img,
                      "--pubkey", self.rel_pub])
            v2 = run(["verify", "--manifest", m1, "--image", self.img,
                      "--pubkey", self.rel_pub])
            self.assertEqual(v1.returncode, 0, v1.stderr)
            self.assertIn("verify: OK", v1.stdout)
            self.assertIn("signed (ed25519 key_id %s)" % key_id(self.rel_pub), v1.stdout)
            self.assertEqual(v1.stdout, v2.stdout)
            self.assertEqual(run(["verify", "--manifest", m1, "--image", self.img,
                                  "--pubkey", self.evil_pub]).returncode, 1)
            self.assertEqual(run(["verify", "--manifest", m1,
                                  "--image", self.img]).returncode, 1)

            unsigned = os.path.join(d, "unsigned.json")
            self.assertEqual(self.pack1(unsigned).returncode, 0)
            self.assertEqual(run(["verify", "--manifest", unsigned,
                                  "--image", self.img]).returncode, 1)
            self.assertEqual(run(["verify", "--manifest", unsigned, "--image", self.img,
                                  "--allow-unsigned"]).returncode, 0)
            self.assertEqual(run(["verify", "--manifest", unsigned, "--image", self.img,
                                  "--pubkey", self.rel_pub]).returncode, 1)

            m2, m2b = os.path.join(d, "m2.json"), os.path.join(d, "m2b.json")
            self.assertEqual(self.pack1(m2, image=self.img2, key=self.rel).returncode, 0)
            diff = run(["diff", "--old", m1, "--new", m2, "--json"])
            self.assertEqual(diff.returncode, 0, diff.stderr)
            data = json.loads(diff.stdout)
            self.assertEqual(data["changed_chunks"], 2)
            self.assertEqual(data["changed_chunk_indices"], [0, 1])
            self.assertEqual(data["total_chunks"], 256)
            diff2 = run(["diff", "--old", m1, "--new", m2, "--old-image", self.img,
                         "--new-image", self.img2, "--json"])
            self.assertEqual(diff2.returncode, 0, diff2.stderr)
            data2 = json.loads(diff2.stdout)
            self.assertEqual(data2["changed_blocks"], 2)
            self.assertEqual(data2["changed_block_ranges"], [[1, 1], [136, 136]])
            self.assertEqual(data2["delta_speedup"], 16384.0)

    def test_fail_closed_negatives_signature_hash_unit1(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-v1neg-") as d:
            m1 = os.path.join(d, "m1.json")
            self.assertEqual(self.pack1(m1, key=self.rel).returncode, 0)

            flip = os.path.join(d, "flip.hdv")
            shutil.copyfile(self.img, flip)
            with open(flip, "r+b") as fh:
                fh.seek(4_000_000)
                b = fh.read(1)[0]
                fh.seek(4_000_000)
                fh.write(bytes([b ^ 0xFF]))
            r = run(["verify", "--manifest", m1, "--image", flip,
                     "--pubkey", self.rel_pub])
            self.assertEqual(r.returncode, 1)
            self.assertIn("sha-256", r.stderr.lower())

            trunc = os.path.join(d, "trunc.hdv")
            with open(self.img, "rb") as src, open(trunc, "wb") as dst:
                shutil.copyfileobj(src, dst, CHUNK_SIZE)
                dst.truncate(SIZE - 1)
            r = run(["verify", "--manifest", m1, "--image", trunc,
                     "--pubkey", self.rel_pub])
            self.assertEqual(r.returncode, 1)

            doc = read_json(m1)
            tampered = copy.deepcopy(doc)
            tampered["release"]["version"] = "9.9.9"
            tpath = os.path.join(d, "tampered.json")
            with open(tpath, "wb") as fh:
                fh.write(wu.canonical(tampered) + b"\n")
            r = run(["verify", "--manifest", tpath, "--image", self.img,
                     "--pubkey", self.rel_pub])
            self.assertEqual(r.returncode, 1)
            self.assertIn("signature", r.stderr.lower())

            badsig = copy.deepcopy(doc)
            badsig["signature"]["value"] = base64.b64encode(b"\0" * 64).decode()
            bpath = os.path.join(d, "badsig.json")
            with open(bpath, "wb") as fh:
                fh.write(wu.canonical(badsig) + b"\n")
            self.assertEqual(run(["verify", "--manifest", bpath, "--image", self.img,
                                  "--pubkey", self.rel_pub]).returncode, 1)

            r = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--source-date-epoch", EPOCH, "--unit", "1",
                     "--out", os.path.join(d, "unit1.json")])
            self.assertEqual(r.returncode, 1)
            self.assertIn("A2BENCH", r.stderr)

            unit1 = copy.deepcopy(doc)
            unit1["target"]["unit"] = 1
            upath = os.path.join(d, "unit1-tampered.json")
            with open(upath, "wb") as fh:
                fh.write(wu.canonical(unit1) + b"\n")
            r = run(["verify", "--manifest", upath, "--image", self.img,
                     "--allow-unsigned"])
            self.assertEqual(r.returncode, 1)
            self.assertIn("A2BENCH", r.stderr)

            missing = copy.deepcopy(doc)
            del missing["chunks"][5]
            misspath = os.path.join(d, "missing.json")
            with open(misspath, "wb") as fh:
                fh.write(wu.canonical(missing) + b"\n")
            self.assertEqual(run(["verify", "--manifest", misspath, "--image", self.img,
                                  "--allow-unsigned"]).returncode, 1)

            chunkbad = copy.deepcopy(doc)
            chunkbad["chunks"][3]["sha256"] = "0" * 64
            chunkbad.pop("signature", None)
            cbpath = os.path.join(d, "chunkbad.json")
            with open(cbpath, "wb") as fh:
                fh.write(wu.canonical(chunkbad) + b"\n")
            r = run(["verify", "--manifest", cbpath, "--image", self.img,
                     "--allow-unsigned"])
            self.assertEqual(r.returncode, 1)
            self.assertIn("chunk 3", r.stderr)

            r = run(["verify", "--manifest", m1, "--image", self.img,
                     "--pubkey", self.rel_pub, "--slot", "B"])
            self.assertEqual(r.returncode, 1)
            self.assertIn("not slot-bound", r.stderr)

    def test_pack_output_safety_and_diff_image_verification(self):
        with tempfile.TemporaryDirectory(prefix="a2-2484-out-") as d:
            img_copy = os.path.join(d, "img.hdv")
            shutil.copyfile(self.img, img_copy)
            img_before = read_bytes(img_copy)
            base = ["pack", "--image", img_copy, "--commit", COMMIT,
                    "--source-date-epoch", EPOCH]
            r = run(base + ["--signing-key", self.rel, "--out", img_copy])
            self.assertEqual(r.returncode, 1)
            self.assertNotIn("Traceback", r.stderr)
            self.assertIn("refusing to overwrite input image", r.stderr)
            self.assertEqual(read_bytes(img_copy), img_before)

            key_copy = os.path.join(d, "key.pem")
            shutil.copyfile(self.rel, key_copy)
            key_before = read_bytes(key_copy)
            r = run(base + ["--signing-key", key_copy, "--out", key_copy])
            self.assertEqual(r.returncode, 1)
            self.assertIn("refusing to overwrite input signing key", r.stderr)
            self.assertEqual(read_bytes(key_copy), key_before)

            r = run(base + ["--signing-key", self.rel, "--out", ""])
            self.assertEqual(r.returncode, 1)
            self.assertIn("--out", r.stderr)

            victim = os.path.join(d, "victim.txt")
            with open(victim, "wb") as fh:
                fh.write(b"safe")
            link = os.path.join(d, "out-link.json")
            os.symlink(victim, link)
            r = run(base + ["--signing-key", self.rel, "--out", link])
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(read_bytes(victim), b"safe")
            self.assertFalse(os.path.islink(link))
            self.assertEqual(read_json(link)["schema"], SCHEMA1)
            self.assertEqual([n for n in os.listdir(d) if n.endswith(".tmp")], [])

            m1, m2 = os.path.join(d, "m1.json"), os.path.join(d, "m2.json")
            self.assertEqual(self.pack1(m1, key=self.rel).returncode, 0)
            self.assertEqual(self.pack1(m2, image=self.img2, key=self.rel).returncode, 0)
            r = run(["diff", "--old", m1, "--new", m2,
                     "--old-image", self.img2, "--new-image", self.img2, "--json"])
            self.assertEqual(r.returncode, 1)
            self.assertIn("old image whole-image SHA-256 mismatch", r.stderr)

            doc = read_json(m1)
            doc["chunks"][3]["sha256"] = "0" * 64
            doc.pop("signature", None)
            chunkbad = os.path.join(d, "chunkbad.json")
            with open(chunkbad, "wb") as fh:
                fh.write(wu.canonical(doc) + b"\n")
            r = run(["diff", "--old", chunkbad, "--new", m2,
                     "--old-image", self.img, "--new-image", self.img2, "--json"])
            self.assertEqual(r.returncode, 1)
            self.assertIn("old image chunk 3 SHA-256 mismatch", r.stderr)


class SignedABCliTests(AssetTestCase):
    def test_invalid_key_and_empty_args_fail_cleanly(self):
        with tempfile.TemporaryDirectory(prefix="a2-2398-args-") as d:
            badkey = os.path.join(d, "bad.pem")
            with open(badkey, "w", encoding="ascii") as fh:
                fh.write("not a key\n")
            out = os.path.join(d, "bad.json")
            r = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--source-date-epoch", EPOCH, "--signing-key", badkey,
                     "--out", out])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertNotIn("Traceback", r.stderr)
            self.assertIn("signing failed", r.stderr.lower())
            self.assertFalse(os.path.exists(out))

            m1 = os.path.join(d, "m1.json")
            self.assertEqual(self.pack1(m1, key=self.rel).returncode, 0)
            r = run(["verify", "--manifest", m1, "--image", self.img,
                     "--pubkey", badkey])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertNotIn("Traceback", r.stderr)
            self.assertIn("bad public key", r.stderr)

            r = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--source-date-epoch", EPOCH, "--signing-key", "",
                     "--out", os.path.join(d, "empty-key.json")])
            self.assertEqual(r.returncode, 1)
            self.assertNotIn("Traceback", r.stderr)
            self.assertIn("--signing-key", r.stderr)
            r = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--source-date-epoch", EPOCH, "--version", "",
                     "--out", os.path.join(d, "empty-version.json")])
            self.assertEqual(r.returncode, 1)
            self.assertNotIn("Traceback", r.stderr)
            self.assertIn("--version", r.stderr)
            r = run(["verify", "--manifest", m1, "--image", self.img,
                     "--pubkey", self.rel_pub, "--bcb", ""])
            self.assertEqual(r.returncode, 1)
            self.assertNotIn("Traceback", r.stderr)
            self.assertIn("not slot-bound", r.stderr)

            m2 = os.path.join(d, "m2.json")
            self.assertEqual(self.pack2(m2, key=self.rel).returncode, 0)
            r = run(["verify", "--manifest", m2, "--image", self.img,
                     "--slot", "B", "--pubkey", self.rel_pub, "--bcb", ""])
            self.assertEqual(r.returncode, 1)
            self.assertNotIn("Traceback", r.stderr)
            r = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--source-date-epoch", EPOCH, "--slot", "B",
                     "--rollback-index", "2", "--signing-key", self.rel,
                     "--keyring", "", "--out", os.path.join(d, "empty-kr.json")])
            self.assertEqual(r.returncode, 1)
            self.assertNotIn("Traceback", r.stderr)
            self.assertIn("--keyring", r.stderr)
            self.assertFalse(os.path.exists(os.path.join(d, "empty-kr.json")))

    def test_ab_pack_signed_deterministic_and_verify(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-ab-") as d:
            m2, m2b = os.path.join(d, "slot.json"), os.path.join(d, "slot2.json")
            p = self.pack2(m2, key=self.rel)
            self.assertEqual(p.returncode, 0, p.stderr)
            p = self.pack2(m2b, key=self.rel)
            self.assertEqual(p.returncode, 0, p.stderr)
            raw = read_bytes(m2)
            self.assertEqual(raw, read_bytes(m2b))
            doc = json.loads(raw)
            self.assertEqual(doc["schema"], SCHEMA2)
            self.assertEqual(doc["product"], "wozix")
            self.assertEqual(doc["target"], {"device": "drive4", "slot": "B"})
            self.assertEqual(doc["release"]["commit"], COMMIT)
            self.assertEqual(doc["release"]["source_date_epoch"], int(EPOCH))
            self.assertEqual(doc["release"]["rollback_index"], 3)
            self.assertEqual(doc["release"]["version"], "2.0")
            self.assertEqual(doc["image"]["size"], SIZE)
            self.assertEqual(doc["chunk_size"], CHUNK_SIZE)
            self.assertEqual(len(doc["chunks"]), 256)
            self.assertTrue(all(isinstance(c, str) and len(c) == 64 for c in doc["chunks"]))
            self.assertEqual(doc["signature"]["alg"], "ed25519")
            self.assertEqual(doc["signature"]["key_id"], key_id(self.rel_pub))
            self.assertEqual(len(base64.b64decode(doc["signature"]["value"], validate=True)), 64)

            p = run_bytes(["pack", "--image", self.img, "--commit", COMMIT,
                           "--source-date-epoch", EPOCH, "--slot", "B",
                           "--rollback-index", "3", "--signing-key", self.rel,
                           "--version", "2.0"])
            self.assertEqual(p.returncode, 0, p.stderr.decode())
            self.assertEqual(p.stdout, raw)

            v = self.verify2(m2, pub=self.rel_pub)
            self.assertEqual(v.returncode, 0, v.stderr)
            self.assertIn("verify: OK", v.stdout)
            self.assertIn("ab slot=B", v.stdout)
            self.assertIn("rollback_index=3", v.stdout)
            self.assertEqual(v.stdout, self.verify2(m2, pub=self.rel_pub).stdout)
            self.assertEqual(self.verify2(m2, pub=self.evil_pub).returncode, 1)

            # Explicit --unit 4 works; unit 1 is always refused.
            m_unit4 = os.path.join(d, "slot-unit4.json")
            self.assertEqual(self.pack2(m_unit4, key=self.rel,
                                        extra=["--unit", "4"]).returncode, 0)
            r = self.pack2(os.path.join(d, "slot-unit1.json"), key=self.rel,
                           extra=["--unit", "1"])
            self.assertEqual(r.returncode, 1)
            self.assertIn("A2BENCH", r.stderr)

    def test_ab_negative_signatures(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-absig-") as d:
            m2 = os.path.join(d, "slot.json")
            self.assertEqual(self.pack2(m2, key=self.rel).returncode, 0)
            doc = read_json(m2)

            tampered = copy.deepcopy(doc)
            tampered["release"]["version"] = "9.9.9"
            tpath = os.path.join(d, "tampered.json")
            with open(tpath, "wb") as fh:
                fh.write(wu.canonical(tampered) + b"\n")
            r = self.verify2(tpath, pub=self.rel_pub)
            self.assertEqual(r.returncode, 1)
            self.assertIn("signature", r.stderr.lower())

            tampered_slot = copy.deepcopy(doc)
            tampered_slot["target"]["slot"] = "A"
            spath = os.path.join(d, "tampered-slot.json")
            with open(spath, "wb") as fh:
                fh.write(wu.canonical(tampered_slot) + b"\n")
            r = self.verify2(spath, pub=self.rel_pub)
            self.assertEqual(r.returncode, 1)
            self.assertIn("signature", r.stderr.lower())

            badsig = copy.deepcopy(doc)
            badsig["signature"]["value"] = base64.b64encode(b"\0" * 64).decode()
            bpath = os.path.join(d, "badsig.json")
            with open(bpath, "wb") as fh:
                fh.write(wu.canonical(badsig) + b"\n")
            self.assertEqual(self.verify2(bpath, pub=self.rel_pub).returncode, 1)

            badkid = copy.deepcopy(doc)
            badkid["signature"]["key_id"] = "0" * 64
            kpath = os.path.join(d, "badkid.json")
            with open(kpath, "wb") as fh:
                fh.write(wu.canonical(badkid) + b"\n")
            self.assertEqual(self.verify2(kpath, pub=self.rel_pub).returncode, 1)

            # A valid signature made by an untrusted attacker key is refused.
            evil_manifest = os.path.join(d, "evil-slot.json")
            self.assertEqual(self.pack2(evil_manifest, key=self.evil).returncode, 0)
            r = self.verify2(evil_manifest, pub=self.rel_pub)
            self.assertEqual(r.returncode, 1)
            self.assertEqual(self.verify2(evil_manifest, pub=self.evil_pub).returncode, 0)

            # Attacker-trusted pubkey cannot validate a release-signed manifest.
            r = self.verify2(m2, pub=self.evil_pub)
            self.assertEqual(r.returncode, 1)
            self.assertIn("key_id", r.stderr)

    def test_ab_negative_hash_cases(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-abhash-") as d:
            m2 = os.path.join(d, "slot.json")
            self.assertEqual(self.pack2(m2, key=self.rel).returncode, 0)
            doc = read_json(m2)

            flip = os.path.join(d, "flip.hdv")
            shutil.copyfile(self.img, flip)
            with open(flip, "r+b") as fh:
                fh.seek(12345)
                b = fh.read(1)[0]
                fh.seek(12345)
                fh.write(bytes([b ^ 0xFF]))
            r = run(["verify", "--manifest", m2, "--image", flip,
                     "--slot", "B", "--pubkey", self.rel_pub])
            self.assertEqual(r.returncode, 1)
            self.assertIn("sha256", r.stderr.lower())

            trunc = os.path.join(d, "trunc.hdv")
            with open(self.img, "rb") as src, open(trunc, "wb") as dst:
                shutil.copyfileobj(src, dst, CHUNK_SIZE)
                dst.truncate(SIZE - 1)
            r = run(["verify", "--manifest", m2, "--image", trunc,
                     "--slot", "B", "--pubkey", self.rel_pub])
            self.assertEqual(r.returncode, 1)
            self.assertIn("expected", r.stderr)

            oversize = os.path.join(d, "oversize.hdv")
            shutil.copyfile(self.img, oversize)
            with open(oversize, "ab") as fh:
                fh.write(b"\0")
            self.assertEqual(run(["verify", "--manifest", m2, "--image", oversize,
                                  "--slot", "B", "--pubkey", self.rel_pub]).returncode, 1)

            # Signed manifest whose payload hashes do not match this image.
            r = run(["verify", "--manifest", m2, "--image", self.img2,
                     "--slot", "B", "--pubkey", self.rel_pub])
            self.assertEqual(r.returncode, 1)

            # Valid signature with a wrong per-chunk digest.
            badchunk = copy.deepcopy(doc)
            badchunk["chunks"][7] = "0" * 64
            cpath = re_sign_manifest(badchunk, self.rel, self.rel_pub,
                                     os.path.join(d, "badchunk.json"))
            r = self.verify2(cpath, pub=self.rel_pub)
            self.assertEqual(r.returncode, 1)
            self.assertIn("chunk 7 sha256 mismatch", r.stderr)

            # Valid signature with a wrong whole-image digest (chunks match).
            badwhole = copy.deepcopy(doc)
            badwhole["image"]["sha256"] = "0" * 64
            wpath = re_sign_manifest(badwhole, self.rel, self.rel_pub,
                                     os.path.join(d, "badwhole.json"))
            r = self.verify2(wpath, pub=self.rel_pub)
            self.assertEqual(r.returncode, 1)
            self.assertIn("whole-image sha256 mismatch", r.stderr)

    def test_ab_slot_and_bcb_rollback_negative(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-abbcb-") as d:
            bcb = os.path.join(d, "bcb.bin")
            p = run(["bcb-init", "--out", bcb, "--active", "A"], tool=SYSUPDATE)
            self.assertEqual(p.returncode, 0, p.stderr)

            mb2 = os.path.join(d, "slot-b-rbi2.json")
            self.assertEqual(self.pack2(mb2, slot="B", rbi=2, key=self.rel).returncode, 0)
            self.assertEqual(self.verify2(mb2, slot="B", pub=self.rel_pub).returncode, 0)
            self.assertEqual(self.verify2(mb2, slot="B", pub=self.rel_pub,
                                          bcb=bcb).returncode, 0)

            r = self.verify2(mb2, slot="A", pub=self.rel_pub)
            self.assertEqual(r.returncode, 1)
            self.assertIn("wrong slot", r.stderr)
            self.assertEqual(self.verify2(mb2, slot=None, pub=self.rel_pub).returncode, 1)
            self.assertEqual(self.verify2(mb2, slot="C", pub=self.rel_pub).returncode, 1)

            ma2 = os.path.join(d, "slot-a-rbi2.json")
            self.assertEqual(self.pack2(ma2, slot="A", rbi=2, key=self.rel).returncode, 0)
            r = self.verify2(ma2, slot="A", pub=self.rel_pub, bcb=bcb)
            self.assertEqual(r.returncode, 1)
            self.assertIn("active slot", r.stderr)

            mb5 = os.path.join(d, "slot-b-rbi5.json")
            self.assertEqual(self.pack2(mb5, slot="B", rbi=5, key=self.rel).returncode, 0)
            p = run(["bcb-stage", "--bcb", bcb, "--manifest", mb5, "--image", self.img,
                     "--slot", "B", "--pubkey", self.rel_pub], tool=SYSUPDATE)
            self.assertEqual(p.returncode, 0, p.stderr)
            p = run(["bcb-boot", "--bcb", bcb], tool=SYSUPDATE)
            self.assertEqual(p.returncode, 0, p.stderr)
            p = run(["bcb-commit", "--bcb", bcb], tool=SYSUPDATE)
            self.assertEqual(p.returncode, 0, p.stderr)
            shown = json.loads(run(["bcb-show", "--bcb", bcb], tool=SYSUPDATE).stdout)
            self.assertEqual((shown["active"], shown["min_rollback"]), ("B", 5))

            ma4 = os.path.join(d, "slot-a-rbi4.json")
            self.assertEqual(self.pack2(ma4, slot="A", rbi=4, key=self.rel).returncode, 0)
            r = self.verify2(ma4, slot="A", pub=self.rel_pub, bcb=bcb)
            self.assertEqual(r.returncode, 1)
            self.assertIn("rollback refused", r.stderr)
            self.assertIn("4 < device minimum 5", r.stderr)

            ma5 = os.path.join(d, "slot-a-rbi5.json")
            self.assertEqual(self.pack2(ma5, slot="A", rbi=5, key=self.rel).returncode, 0)
            self.assertEqual(self.verify2(ma5, slot="A", pub=self.rel_pub,
                                          bcb=bcb).returncode, 0)

            r = self.verify2(mb5, slot="B", pub=self.rel_pub, bcb=bcb)
            self.assertEqual(r.returncode, 1)
            self.assertIn("active slot", r.stderr)

    def test_ab_schema_and_argument_guards(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-abargs-") as d:
            m2 = os.path.join(d, "slot.json")
            self.assertEqual(self.pack2(m2, key=self.rel).returncode, 0)
            m1 = os.path.join(d, "m1.json")
            self.assertEqual(self.pack1(m1, key=self.rel).returncode, 0)

            base = ["pack", "--image", self.img, "--commit", COMMIT,
                    "--source-date-epoch", EPOCH]
            cases = [
                base + ["--slot", "B", "--signing-key", self.rel],
                base + ["--rollback-index", "3", "--signing-key", self.rel],
                base + ["--slot", "C", "--rollback-index", "3", "--signing-key", self.rel],
                base + ["--slot", "B", "--rollback-index", "-1", "--signing-key", self.rel],
                base + ["--slot", "B", "--rollback-index", str(2**32), "--signing-key", self.rel],
                base + ["--slot", "B", "--rollback-index", "3"],
                ["pack", "--image", self.img, "--commit", COMMIT,
                 "--source-date-epoch", str(2**32), "--slot", "B",
                 "--rollback-index", "3", "--signing-key", self.rel],
                ["pack", "--image", self.img, "--commit", COMMIT,
                 "--source-date-epoch", EPOCH, "--slot", "B",
                 "--rollback-index", "3", "--signing-key", os.path.join(d, "missing.pem")],
            ]
            for args in cases:
                r = run(args)
                self.assertEqual(r.returncode, 1, (args, r.stdout, r.stderr))

            # Verify dispatch guards and schema confusion.
            self.assertEqual(self.verify2(m2, pub=None).returncode, 1)
            self.assertEqual(self.verify2(m2, pub=self.rel_pub, keyring="k.json",
                                          extra=["--allow-unsigned"]).returncode, 1)
            self.assertEqual(self.verify2(m2, pub=self.rel_pub, keyring="k.json").returncode, 1)
            for extra in (["--slot", "B"], ["--keyring", "k.json"], ["--bcb", "b.bin"]):
                r = run(["verify", "--manifest", m1, "--image", self.img,
                         "--pubkey", self.rel_pub] + extra)
                self.assertEqual(r.returncode, 1, (extra, r.stderr))
                self.assertIn("not slot-bound", r.stderr)

            malformed = os.path.join(d, "malformed.json")
            with open(malformed, "wb") as fh:
                fh.write(b"not json")
            r = self.verify2(malformed, pub=self.rel_pub)
            self.assertEqual(r.returncode, 1)
            self.assertIn("wozix-update:", r.stderr)
            r = self.verify2(os.path.join(d, "missing.json"), pub=self.rel_pub)
            self.assertEqual(r.returncode, 1)
            r = run(["verify", "--manifest", m2, "--image", os.path.join(d, "missing.hdv"),
                     "--slot", "B", "--pubkey", self.rel_pub])
            self.assertEqual(r.returncode, 1)
            bad_slot_doc = os.path.join(d, "slot-c.json")
            doc = read_json(m2)
            doc["target"]["slot"] = "C"
            with open(bad_slot_doc, "wb") as fh:
                fh.write(wu.canonical(doc) + b"\n")
            self.assertEqual(self.verify2(bad_slot_doc, slot="C",
                                          pub=self.rel_pub).returncode, 1)

    def test_ab_keyring_passthrough(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-abkr-") as d:
            kr = os.path.join(d, "keyring.json")
            p = run(["keyring-init", "--pubkey", self.rel_pub, "--out", kr],
                    tool=SYSUPDATE)
            self.assertEqual(p.returncode, 0, p.stderr)
            m2 = os.path.join(d, "slot.json")
            p = self.pack2(m2, key=self.rel, extra=["--keyring", kr])
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertEqual(self.verify2(m2, pub=None, keyring=kr).returncode, 0)

            p = run(["keyring-rotate", "--keyring", kr, "--pubkey", self.next_pub],
                    tool=SYSUPDATE)
            self.assertEqual(p.returncode, 0, p.stderr)
            # Retired key still verifies the old release but cannot sign a new one.
            self.assertEqual(self.verify2(m2, pub=None, keyring=kr).returncode, 0)
            r = self.pack2(os.path.join(d, "retired-sign.json"), key=self.rel,
                           extra=["--keyring", kr])
            self.assertEqual(r.returncode, 1)
            self.assertIn("retired", r.stderr)
            self.assertEqual(self.pack2(os.path.join(d, "new-sign.json"),
                                        key=self.next_key, extra=["--keyring", kr]).returncode, 0)

            p = run(["keyring-revoke", "--keyring", kr, "--key-id", key_id(self.rel_pub)],
                    tool=SYSUPDATE)
            self.assertEqual(p.returncode, 0, p.stderr)
            r = self.verify2(m2, pub=None, keyring=kr)
            self.assertEqual(r.returncode, 1)
            self.assertIn("revoked", r.stderr)

    def test_ab_diff_mixed_and_ab_schemas(self):
        with tempfile.TemporaryDirectory(prefix="a2-2241-abdiff-") as d:
            m1o, m1n = os.path.join(d, "m1o.json"), os.path.join(d, "m1n.json")
            m2o, m2n = os.path.join(d, "m2o.json"), os.path.join(d, "m2n.json")
            self.assertEqual(self.pack1(m1o, key=self.rel).returncode, 0)
            self.assertEqual(self.pack1(m1n, image=self.img2, key=self.rel).returncode, 0)
            self.assertEqual(self.pack2(m2o, key=self.rel).returncode, 0)
            self.assertEqual(self.pack2(m2n, image=self.img2, rbi=4,
                                        key=self.rel).returncode, 0)
            for old, new in ((m2o, m2n), (m1o, m2n)):
                r = run(["diff", "--old", old, "--new", new, "--old-image", self.img,
                         "--new-image", self.img2, "--json"])
                self.assertEqual(r.returncode, 0, r.stderr)
                data = json.loads(r.stdout)
                self.assertEqual(data["changed_chunks"], 2)
                self.assertEqual(data["changed_chunk_indices"], [0, 1])
                self.assertEqual(data["total_chunks"], 256)
                self.assertEqual(data["changed_blocks"], 2)
                self.assertEqual(data["changed_block_ranges"], [[1, 1], [136, 136]])
                self.assertEqual(data["delta_speedup"], 16384.0)
            same = run(["diff", "--old", m1o, "--new", m2o, "--json"])
            self.assertEqual(same.returncode, 0, same.stderr)
            self.assertEqual(json.loads(same.stdout)["changed_chunks"], 0)


class HardeningBoundsCliTests(AssetTestCase):
    def test_key_file_size_bound_and_regular_file_guard(self):
        with tempfile.TemporaryDirectory(prefix="a2-2691-keybound-") as d:
            exact = os.path.join(d, "exact.pem")
            over = os.path.join(d, "over.pem")
            with open(exact, "wb") as fh:
                fh.write(b"x" * wu.MAX_KEY_FILE_BYTES)
            with open(over, "wb") as fh:
                fh.write(b"x" * (wu.MAX_KEY_FILE_BYTES + 1))
            wu._validate_key_file(exact, "signing key")
            with self.assertRaisesRegex(wu.Fail, "exceeds"):
                wu._validate_key_file(over, "signing key")
            with self.assertRaisesRegex(wu.Fail, "not a regular file"):
                wu._validate_key_file(d, "signing key")
            r = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--source-date-epoch", EPOCH, "--signing-key", over,
                     "--out", os.path.join(d, "out.json")])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertIn("exceeds", r.stderr)
            self.assertNotIn("Traceback", r.stderr)
            self.assertLessEqual(len(r.stderr.encode()), 1600)
            m1 = os.path.join(d, "m1.json")
            self.assertEqual(self.pack1(m1, key=self.rel).returncode, 0)
            r = run(["verify", "--manifest", m1, "--image", self.img,
                     "--pubkey", over])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertIn("exceeds", r.stderr)
            self.assertNotIn("Traceback", r.stderr)

    def test_cli_epoch_version_and_bounded_diagnostics(self):
        with tempfile.TemporaryDirectory(prefix="a2-2691-clibounds-") as d:
            ver128 = os.path.join(d, "ver128.json")
            p = self.pack1(ver128, extra=["--version", "v" * wu.MAX_VERSION_CHARS])
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertEqual(read_json(ver128)["release"]["version"],
                             "v" * wu.MAX_VERSION_CHARS)
            r = self.pack1(os.path.join(d, "ver129.json"),
                           extra=["--version", "v" * (wu.MAX_VERSION_CHARS + 1)])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertIn("--version", r.stderr)
            self.assertNotIn("Traceback", r.stderr)
            r = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--source-date-epoch", str(wu.MAX_EPOCH),
                     "--out", os.path.join(d, "epoch.json")])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertIn("--source-date-epoch", r.stderr)
            r = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--out", os.path.join(d, "env-epoch.json")],
                    )
            self.assertEqual(r.returncode, 1)
            r = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--source-date-epoch", "1", "--version", "v" * 5000,
                     "--out", os.path.join(d, "longver.json"), "--json"])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertNotIn("Traceback", r.stderr)
            self.assertLessEqual(len(r.stderr.encode()), 1024)
            doc = json.loads(r.stderr)
            self.assertEqual(set(doc), {"error", "error_type"})
            self.assertLessEqual(len(doc["error"]), wu.MAX_ERROR_CHARS + 16)
            self.assertIn("--version", doc["error"])
            # Huge integer CLI literals are rejected as usage (exit 2),
            # never expanded or echoed in full.
            huge = "9" * 5000
            for args in (
                ["pack", "--image", self.img, "--commit", COMMIT,
                 "--source-date-epoch", huge, "--out", os.path.join(d, "x.json")],
                ["pack", "--image", self.img, "--commit", COMMIT,
                 "--source-date-epoch", EPOCH, "--unit", huge,
                 "--out", os.path.join(d, "y.json")],
            ):
                r = run(args)
                self.assertEqual(r.returncode, 2)
                self.assertEqual(r.stdout, "")
                self.assertLessEqual(len(r.stderr.encode()), 1600)
                self.assertNotIn("9" * 64, r.stderr)
                self.assertNotIn("Traceback", r.stderr)

    def test_x25519_pubkey_rejected_as_not_ed25519(self):
        with tempfile.TemporaryDirectory(prefix="a2-2691-keytype-") as d:
            seed = hashlib.sha256(b"a2-2691-x25519").digest()
            der = bytes.fromhex(
                "302e020100300506032b656e04220420") + seed
            p = subprocess.run([OPENSSL, "pkey", "-inform", "DER",
                                "-outform", "PEM"], input=der,
                               check=True, capture_output=True)
            key = os.path.join(d, "x.pem")
            pub = os.path.join(d, "x.pub")
            with open(key, "wb") as fh:
                fh.write(p.stdout)
            subprocess.run([OPENSSL, "pkey", "-in", key, "-pubout",
                            "-out", pub], check=True, capture_output=True)
            with self.assertRaisesRegex(wu.Fail, "Ed25519"):
                wu.key_id_of(pub)
            m1 = os.path.join(d, "m1.json")
            self.assertEqual(self.pack1(m1, key=self.rel).returncode, 0)
            r = run(["verify", "--manifest", m1, "--image", self.img,
                     "--pubkey", pub])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertIn("Ed25519", r.stderr)

    def test_regular_file_io_respects_bounds_and_fifos(self):
        with tempfile.TemporaryDirectory(prefix="a2-2691-io-") as d:
            fifo = os.path.join(d, "input.fifo")
            os.mkfifo(fifo)
            r = run(["verify", "--manifest", fifo, "--image", self.img,
                     "--allow-unsigned"])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertIn("not a regular file", r.stderr)
            big = os.path.join(d, "big.json")
            with open(big, "wb") as fh:
                fh.write(b" " * (wu.MAX_MANIFEST_BYTES + 1))
            r = run(["verify", "--manifest", big, "--image", self.img,
                     "--allow-unsigned"])
            self.assertEqual(r.returncode, 1)
            self.assertIn("exceeds", r.stderr)
            array = os.path.join(d, "array.json")
            with open(array, "wb") as fh:
                fh.write(b"[]")
            r = run(["verify", "--manifest", array, "--image", self.img,
                     "--allow-unsigned"])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertNotIn("Traceback", r.stderr)
            self.assertIn("manifest must be a JSON object", r.stderr)
            # Deeply nested objects exercise the JSON parser's recursion
            # limit on recursive scanners (CPython <=3.13) and decode to a
            # non-manifest object on iterative scanners (CPython 3.14+).
            deep = os.path.join(d, "deep.json")
            with open(deep, "wb") as fh:
                fh.write(b'{"a":' * 2000 + b"1" + b"}" * 2000)
            r = run(["verify", "--manifest", deep, "--image", self.img,
                     "--allow-unsigned"])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertNotIn("Traceback", r.stderr)
            self.assertTrue(
                "nesting too deep" in r.stderr or "unknown top-level key" in r.stderr,
                r.stderr)

    def test_deep_json_recursion_error_handler_is_deterministic(self):
        with tempfile.TemporaryDirectory(prefix="a2-4045-deepjson-") as d:
            deep = os.path.join(d, "deep.json")
            with open(deep, "wb") as fh:
                fh.write(b'{"a":' * 2000 + b"1" + b"}" * 2000)
            orig_loads = wu.json.loads

            def recursive_scanner_limit(*args, **kwargs):
                raise RecursionError("simulated recursive scanner limit")

            wu.json.loads = recursive_scanner_limit
            try:
                with self.assertRaisesRegex(wu.Fail, "nesting too deep"):
                    wu._load_json_manifest(deep)
            finally:
                wu.json.loads = orig_loads

    def test_missing_and_unreadable_files_fail_closed_without_traceback(self):
        with tempfile.TemporaryDirectory(prefix="a2-4045-iofail-") as d:
            missing = os.path.join(d, "missing.json")
            r = run(["verify", "--manifest", missing, "--image", self.img,
                     "--allow-unsigned"])
            self.assertEqual(r.returncode, 1)
            self.assertEqual(r.stdout, "")
            self.assertNotIn("Traceback", r.stderr)
            self.assertIn("cannot read manifest", r.stderr)
            rj = run(["verify", "--manifest", missing, "--image", self.img,
                      "--allow-unsigned", "--json"])
            self.assertEqual(rj.returncode, 1)
            self.assertEqual(rj.stdout, "")
            self.assertNotIn("Traceback", rj.stderr)
            doc = json.loads(rj.stderr)
            self.assertEqual(set(doc), {"error", "error_type"})
            self.assertEqual(doc["error_type"], "Fail")
            self.assertIn("cannot read manifest", doc["error"])

            for call in (
                lambda: wu._open_regular_file(missing, "manifest"),
                lambda: wu._read_bounded_regular(
                    missing, "manifest", wu.MAX_MANIFEST_BYTES),
                lambda: wu._load_json_manifest(missing),
                lambda: wu.key_id_of(missing),
                lambda: wu.openssl_sign(missing, b"payload"),
                lambda: wu.openssl_verify(missing, b"payload", b"\x00" * 64),
            ):
                with self.assertRaisesRegex(wu.Fail, "cannot read"):
                    call()
            too_long = os.path.join(d, "x" * 300)
            with self.assertRaisesRegex(wu.Fail, "cannot read"):
                wu._open_regular_file(too_long, "manifest")

            if os.geteuid() == 0:
                return
            locked_manifest = os.path.join(d, "locked.json")
            with open(locked_manifest, "wb") as fh:
                fh.write(b"{}")
            os.chmod(locked_manifest, 0)
            locked_key = os.path.join(d, "locked.pub")
            with open(locked_key, "wb") as fh:
                fh.write(read_bytes(self.rel_pub))
            os.chmod(locked_key, 0)
            locked_priv = os.path.join(d, "locked.pem")
            with open(locked_priv, "wb") as fh:
                fh.write(read_bytes(self.rel))
            os.chmod(locked_priv, 0)
            try:
                r = run(["verify", "--manifest", locked_manifest,
                         "--image", self.img, "--allow-unsigned"])
                self.assertEqual(r.returncode, 1)
                self.assertEqual(r.stdout, "")
                self.assertNotIn("Traceback", r.stderr)
                self.assertIn("cannot read manifest", r.stderr)
                rj = run(["verify", "--manifest", locked_manifest,
                          "--image", self.img, "--allow-unsigned", "--json"])
                self.assertEqual(rj.returncode, 1)
                self.assertEqual(rj.stdout, "")
                self.assertNotIn("Traceback", rj.stderr)
                doc = json.loads(rj.stderr)
                self.assertEqual(doc["error_type"], "Fail")
                self.assertIn("cannot read manifest", doc["error"])

                m1 = os.path.join(d, "m1.json")
                self.assertEqual(self.pack1(m1, key=self.rel).returncode, 0)
                rk = run(["verify", "--manifest", m1, "--image", self.img,
                          "--pubkey", locked_key])
                self.assertEqual(rk.returncode, 1)
                self.assertEqual(rk.stdout, "")
                self.assertNotIn("Traceback", rk.stderr)
                self.assertIn("cannot read public key", rk.stderr)
                rkj = run(["verify", "--manifest", m1, "--image", self.img,
                           "--pubkey", locked_key, "--json"])
                self.assertEqual(rkj.returncode, 1)
                self.assertEqual(rkj.stdout, "")
                self.assertNotIn("Traceback", rkj.stderr)
                doc = json.loads(rkj.stderr)
                self.assertEqual(doc["error_type"], "Fail")
                self.assertIn("cannot read public key", doc["error"])

                for call in (
                    lambda: wu._load_json_manifest(locked_manifest),
                    lambda: wu.key_id_of(locked_key),
                    lambda: wu.openssl_sign(locked_priv, b"payload"),
                    lambda: wu.openssl_verify(
                        locked_key, b"payload", b"\x00" * 64),
                ):
                    with self.assertRaisesRegex(wu.Fail, "cannot read"):
                        call()
            finally:
                os.chmod(locked_manifest, 0o600)
                os.chmod(locked_key, 0o600)
                os.chmod(locked_priv, 0o600)


class JsonOutputTests(AssetTestCase):
    """A2-2270: --json results for manifest/1 and delegated manifest/2."""

    def test_pack_and_verify_json_manifest1_and_ab(self):
        with tempfile.TemporaryDirectory(prefix="a2-2270-json-") as d:
            img_sha = hashlib.sha256(read_bytes(self.img)).hexdigest()
            # manifest/1 signed pack --json --out
            m1 = os.path.join(d, "m1.json")
            p = self.pack1(m1, key=self.rel, extra=["--json"])
            self.assertEqual(p.returncode, 0, p.stderr)
            r = json.loads(p.stdout)
            self.assertEqual(r["schema"], "wozix-update/result/1")
            self.assertEqual(r["command"], "pack")
            self.assertIs(r["ok"], True)
            self.assertEqual(r["manifest_schema"], SCHEMA1)
            self.assertEqual(r["out"], m1)
            self.assertEqual(r["manifest_sha256"],
                             hashlib.sha256(read_bytes(m1)).hexdigest())
            self.assertEqual(r["image_sha256"], img_sha)
            self.assertEqual(r["key_id"], key_id(self.rel_pub))
            self.assertIs(r["signed"], True)
            self.assertIsNone(r["slot"])
            self.assertIsNone(r["rollback_index"])
            self.assertEqual(r["commit"], COMMIT)
            self.assertEqual(r["source_date_epoch"], int(EPOCH))
            self.assertIsNone(r["version"])

            # unsigned manifest/1 pack --json
            m1u = os.path.join(d, "m1u.json")
            p = self.pack1(m1u, extra=["--json"])
            self.assertEqual(p.returncode, 0, p.stderr)
            ru = json.loads(p.stdout)
            self.assertIs(ru["signed"], False)
            self.assertIsNone(ru["key_id"])

            # manifest/1 verify --json (signed and unsigned)
            p = run(["verify", "--manifest", m1, "--image", self.img,
                     "--pubkey", self.rel_pub, "--json"])
            self.assertEqual(p.returncode, 0, p.stderr)
            rv = json.loads(p.stdout)
            self.assertEqual(rv["schema"], "wozix-update/result/1")
            self.assertEqual(rv["command"], "verify")
            self.assertIs(rv["ok"], True)
            self.assertEqual(rv["manifest_schema"], SCHEMA1)
            self.assertIsNone(rv["slot"])
            self.assertIsNone(rv["rollback_index"])
            self.assertEqual(rv["image_sha256"], img_sha)
            self.assertEqual(rv["key_id"], key_id(self.rel_pub))
            self.assertIs(rv["signed"], True)
            self.assertEqual(rv["unit"], 4)
            self.assertEqual(rv["chunks"], 256)
            p = run(["verify", "--manifest", m1u, "--image", self.img,
                     "--allow-unsigned", "--json"])
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIs(json.loads(p.stdout)["signed"], False)
            # --json refusal contract: {"error","error_type"} on stderr, exit 1.
            p = run(["verify", "--manifest", os.path.join(d, "nope.json"),
                     "--image", self.img, "--pubkey", self.rel_pub, "--json"])
            self.assertEqual(p.returncode, 1)
            self.assertEqual(p.stdout, "")
            err = json.loads(p.stderr)
            self.assertEqual(set(err), {"error", "error_type"})
            self.assertTrue(err["error"])
            self.assertTrue(err["error_type"])
            t = run(["verify", "--manifest", m1, "--image", self.img,
                     "--pubkey", self.rel_pub])
            self.assertEqual(t.returncode, 0, t.stderr)
            self.assertTrue(t.stdout.startswith("verify: OK  unit=4"))

            # manifest/2 pack --json --out
            m2 = os.path.join(d, "m2.json")
            p = self.pack2(m2, slot="A", rbi=4, key=self.rel,
                           extra=["--json"])
            self.assertEqual(p.returncode, 0, p.stderr)
            r2 = json.loads(p.stdout)
            self.assertEqual(r2["schema"], "wozix-update/result/1")
            self.assertEqual(r2["command"], "pack")
            self.assertIs(r2["ok"], True)
            self.assertEqual(r2["manifest_schema"], SCHEMA2)
            self.assertEqual(r2["out"], m2)
            self.assertEqual(r2["manifest_sha256"],
                             hashlib.sha256(read_bytes(m2)).hexdigest())
            self.assertEqual(r2["slot"], "A")
            self.assertEqual(r2["rollback_index"], 4)
            self.assertEqual(r2["commit"], COMMIT)
            self.assertEqual(r2["source_date_epoch"], int(EPOCH))
            self.assertEqual(r2["version"], "2.0")
            self.assertEqual(r2["image_sha256"], img_sha)
            self.assertEqual(r2["key_id"], key_id(self.rel_pub))

            # manifest/2 verify --json with BCB view
            bcb = os.path.join(d, "bcb.bin")
            self.assertEqual(run(["bcb-init", "--out", bcb, "--active", "B"],
                                 tool=SYSUPDATE).returncode, 0)
            p = self.verify2(m2, slot="A", pub=self.rel_pub, bcb=bcb,
                             extra=["--json"])
            self.assertEqual(p.returncode, 0, p.stderr)
            rv2 = json.loads(p.stdout)
            self.assertEqual(rv2["schema"], "wozix-update/result/1")
            self.assertEqual(rv2["command"], "verify")
            self.assertIs(rv2["ok"], True)
            self.assertEqual(rv2["manifest_schema"], SCHEMA2)
            self.assertEqual(rv2["slot"], "A")
            self.assertEqual(rv2["rollback_index"], 4)
            self.assertEqual(rv2["image_sha256"], img_sha)
            self.assertEqual(rv2["key_id"], key_id(self.rel_pub))
            self.assertIs(rv2["signed"], True)
            self.assertEqual(rv2["bcb_view"]["active"], "B")
            self.assertEqual(rv2["bcb_view"]["min_rollback"], 0)

            # Downgrade guard: commit B rbi=5, then A rbi=4 is refused.
            bcb2 = os.path.join(d, "bcb2.bin")
            self.assertEqual(run(["bcb-init", "--out", bcb2, "--active", "A"],
                                 tool=SYSUPDATE).returncode, 0)
            m5 = os.path.join(d, "m5.json")
            self.assertEqual(self.pack2(m5, slot="B", rbi=5, key=self.rel).returncode, 0)
            self.assertEqual(run(["bcb-stage", "--bcb", bcb2, "--manifest", m5,
                                  "--image", self.img, "--slot", "B", "--pubkey",
                                  self.rel_pub], tool=SYSUPDATE).returncode, 0)
            self.assertEqual(run(["bcb-boot", "--bcb", bcb2], tool=SYSUPDATE).returncode, 0)
            self.assertEqual(run(["bcb-commit", "--bcb", bcb2], tool=SYSUPDATE).returncode, 0)
            p = self.verify2(m2, slot="A", pub=self.rel_pub, bcb=bcb2,
                             extra=["--json"])
            self.assertEqual(p.returncode, 1)
            self.assertEqual(p.stdout, "")
            self.assertIn("rollback refused", p.stderr)
            self.assertIn("4 < device minimum 5", p.stderr)

            # Text verify output is unchanged without --json.
            t = self.verify2(m2, slot="A", pub=self.rel_pub)
            self.assertEqual(t.returncode, 0, t.stderr)
            self.assertIn("verify: OK", t.stdout)
            self.assertIn("ab slot=A", t.stdout)
            self.assertIn("rollback_index=4", t.stdout)

            # --json for pack without --out is a usage error (exit 2).
            p = run(["pack", "--image", self.img, "--commit", COMMIT,
                     "--source-date-epoch", EPOCH, "--slot", "B",
                     "--rollback-index", "3", "--signing-key", self.rel,
                     "--json"])
            self.assertEqual(p.returncode, 2)
            self.assertEqual(p.stdout, "")
            self.assertIn("--out", p.stderr)
            p = self.pack1(None, key=self.rel, extra=["--json"])
            self.assertEqual(p.returncode, 2)
            self.assertEqual(p.stdout, "")

            # Strict manifest schema errors stay clean JSON/text refusals.
            bad_doc = read_json(m1)
            bad_doc["signature"]["value"] = 5
            bad_path = os.path.join(d, "bad-sig-type.json")
            with open(bad_path, "wb") as fh:
                fh.write(wu.canonical(bad_doc) + b"\n")
            p = run(["verify", "--manifest", bad_path, "--image", self.img,
                     "--pubkey", self.rel_pub, "--json"])
            self.assertEqual(p.returncode, 1)
            self.assertEqual(p.stdout, "")
            self.assertNotIn("Traceback", p.stderr)
            err = json.loads(p.stderr)
            self.assertEqual(set(err), {"error", "error_type"})
            self.assertIn("signature.value", err["error"])
            raw_m1 = read_bytes(m1).decode("ascii")
            for label, text, frag in (
                    ("dup", raw_m1.replace('"product":"wozix"',
                                           '"product":"wozix","product":"wozix"', 1),
                     "duplicate JSON key"),
                    ("nan", raw_m1.replace('"source_date_epoch":' + EPOCH,
                                           '"source_date_epoch":NaN', 1),
                     "non-finite JSON constant")):
                path = os.path.join(d, label + ".json")
                with open(path, "w", encoding="ascii") as fh:
                    fh.write(text)
                p = run(["verify", "--manifest", path, "--image", self.img,
                         "--pubkey", self.rel_pub])
                self.assertEqual(p.returncode, 1)
                self.assertEqual(p.stdout, "")
                self.assertNotIn("Traceback", p.stderr)
                self.assertIn(frag, p.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
