#!/usr/bin/env python3
"""HOST-only tests for tools/a2ota.py (A2-2372).

Covers deterministic manifest creation, canonical JSON and schema exactness,
Ed25519 (openssl backend) and HMAC-SHA256 create/verify roundtrips, tampered
and malformed manifests, missing/truncated/appended/bit-flipped images,
wrong keys/slots/algorithms, key and image bounds, and CLI exit semantics.
No guest bytes, card, serial device, emulator, Docker or network access.
"""
import base64
import hashlib
import hmac
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOOL = str(HERE / "a2ota.py")
SCHEMA = "a2ota/manifest/1"
RESULT_SCHEMA = "a2ota/result/1"
MAX_IMAGE_BYTES = 1 << 30
MAX_MANIFEST_BYTES = 64 * 1024


def canonical(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":"),
                      ensure_ascii=True).encode("ascii")


def body(manifest):
    return canonical({k: v for k, v in manifest.items() if k != "signature"})


class Base(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(prefix="a2ota-test-")
        self.addCleanup(self._tmp.cleanup)
        self.dir = Path(self._tmp.name)
        self.payload = bytes((i * 7 + 3) % 256 for i in range(4099))
        self.image = self.dir / "payload.bin"
        self.image.write_bytes(self.payload)
        self.hmac_key = bytes(range(32))
        self.hkey = self.dir / "hmac.key"
        self.hkey.write_bytes(self.hmac_key)

    def run_tool(self, *args, env=None):
        e = os.environ.copy()
        if env:
            e.update(env)
        return subprocess.run(
            [sys.executable, "-I", "-B", TOOL] + [str(a) for a in args],
            capture_output=True, timeout=60, env=e)

    def create_hmac(self, *, image=None, slot="B", version="1.2.3",
                    out=None, key=None, image_name=None, env=None):
        args = ["create", "--image", image or self.image, "--slot", slot,
                "--version", version, "--hmac-key-file", key or self.hkey]
        if image_name is not None:
            args += ["--image-name", image_name]
        if out is not None:
            args += ["--out", out]
        return self.run_tool(*args, env=env)

    def make_manifest(self, **kwargs):
        out = kwargs.pop("out", None) or self.dir / "manifest.json"
        proc = self.create_hmac(out=out, **kwargs)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        return out, json.loads(out.read_text(encoding="utf-8"))

    def verify(self, manifest, *, image=None, slot="B", key=None, json_out=False,
               env=None):
        args = ["verify", "--manifest", manifest, "--image", image or self.image,
                "--slot", slot, "--hmac-key-file", key or self.hkey]
        if json_out:
            args.append("--json")
        return self.run_tool(*args, env=env)

    def make_ed25519_pair(self, prefix="ed"):
        if not shutil.which("openssl"):
            self.skipTest("openssl not available for Ed25519 tests")
        priv = self.dir / (prefix + ".pem")
        pub = self.dir / (prefix + ".pub")
        subprocess.run(["openssl", "genpkey", "-algorithm", "ED25519",
                        "-out", str(priv)], check=True, capture_output=True)
        subprocess.run(["openssl", "pkey", "-in", str(priv), "-pubout",
                        "-out", str(pub)], check=True, capture_output=True)
        return priv, pub


class HmacTests(Base):
    def test_create_is_deterministic_and_schema_exact(self):
        m1, obj = self.make_manifest(out=self.dir / "m1.json")
        raw1 = m1.read_bytes()
        self.assertTrue(raw1.endswith(b"\n"))
        self.assertEqual(raw1, canonical(obj) + b"\n")
        self.assertEqual(set(obj), {"schema", "slot", "version", "image", "signature"})
        self.assertEqual(obj["schema"], SCHEMA)
        self.assertEqual(obj["slot"], "B")
        self.assertEqual(obj["version"], "1.2.3")
        self.assertEqual(set(obj["image"]), {"name", "byte_length", "sha256"})
        self.assertEqual(obj["image"]["name"], "payload.bin")
        self.assertEqual(obj["image"]["byte_length"], len(self.payload))
        self.assertEqual(obj["image"]["sha256"],
                         hashlib.sha256(self.payload).hexdigest())
        sig = obj["signature"]
        self.assertEqual(set(sig), {"alg", "key_id", "value"})
        self.assertEqual(sig["alg"], "hmac-sha256")
        self.assertEqual(sig["key_id"], hashlib.sha256(self.hmac_key).hexdigest())
        self.assertEqual(base64.b64decode(sig["value"], validate=True),
                         hmac.new(self.hmac_key, body(obj), hashlib.sha256).digest())

        proc = self.create_hmac(out=self.dir / "m2.json")
        self.assertEqual(proc.returncode, 0)
        self.assertEqual(proc.stdout, b"")
        self.assertEqual(m1.read_bytes(), (self.dir / "m2.json").read_bytes())

        proc = self.create_hmac()
        self.assertEqual(proc.returncode, 0)
        self.assertEqual(proc.stdout, raw1)
        self.assertEqual(proc.stderr, b"")
        self.assertEqual(list(self.dir.glob(".a2ota-manifest.*")), [])

    def test_verify_roundtrip_json_and_text(self):
        manifest, obj = self.make_manifest()
        proc = self.verify(manifest, json_out=True)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        self.assertEqual(proc.stderr, b"")
        result = json.loads(proc.stdout.decode("ascii"))
        self.assertEqual(result, {
            "schema": RESULT_SCHEMA,
            "ok": True,
            "slot": "B",
            "version": "1.2.3",
            "image": {
                "name": "payload.bin",
                "byte_length": len(self.payload),
                "sha256": hashlib.sha256(self.payload).hexdigest(),
            },
            "alg": "hmac-sha256",
            "key_id": hashlib.sha256(self.hmac_key).hexdigest(),
        })
        self.assertEqual(proc.stdout, canonical(result) + b"\n")
        proc = self.verify(manifest)
        self.assertEqual(proc.returncode, 0)
        text = proc.stdout.decode("ascii")
        self.assertIn("a2ota: OK", text)
        self.assertIn("slot=B", text)
        self.assertIn("version=1.2.3", text)
        self.assertIn("alg=hmac-sha256", text)

    def test_create_slot_a_zero_length_and_image_name_override(self):
        empty = self.dir / "empty.bin"
        empty.write_bytes(b"")
        out = self.dir / "empty.json"
        proc = self.create_hmac(image=empty, slot="A", version="v0",
                                out=out, image_name="firmware-empty.bin")
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        obj = json.loads(out.read_text(encoding="utf-8"))
        self.assertEqual(obj["slot"], "A")
        self.assertEqual(obj["image"]["name"], "firmware-empty.bin")
        self.assertEqual(obj["image"]["byte_length"], 0)
        self.assertEqual(obj["image"]["sha256"], hashlib.sha256(b"").hexdigest())
        proc = self.verify(out, image=empty, slot="A", json_out=True)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        self.assertEqual(json.loads(proc.stdout)["image"]["byte_length"], 0)

    def test_wrong_slot_wrong_key_and_bad_key_length_fail_closed(self):
        manifest, _ = self.make_manifest()
        proc = self.verify(manifest, slot="A")
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(proc.stdout, b"")
        proc = self.verify(manifest, slot="A", json_out=True)
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(proc.stdout, b"")
        err = json.loads(proc.stderr.decode("ascii"))
        self.assertEqual(err["error_type"], "Fail")
        self.assertIn("slot", err["error"])

        other = self.dir / "other.key"
        other.write_bytes(bytes([0xA5]) * 32)
        proc = self.verify(manifest, key=other)
        self.assertEqual(proc.returncode, 1)
        self.assertIn(b"key_id", proc.stderr)

        short = self.dir / "short.key"
        short.write_bytes(bytes(15))
        proc = self.verify(manifest, key=short)
        self.assertEqual(proc.returncode, 1)
        proc = self.create_hmac(key=short)
        self.assertEqual(proc.returncode, 1)

    def test_hmac_does_not_require_openssl(self):
        manifest = self.dir / "m.json"
        proc = self.create_hmac(out=manifest, env={"OPENSSL": "/nonexistent/openssl"})
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        proc = self.verify(manifest, env={"OPENSSL": "/nonexistent/openssl"})
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))

    def test_pretty_formatted_manifest_verifies_over_canonical_body(self):
        manifest, obj = self.make_manifest()
        pretty = self.dir / "pretty.json"
        pretty.write_text(json.dumps(obj, indent=2) + "\n", encoding="utf-8")
        proc = self.verify(pretty)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))


class Ed25519Tests(Base):
    def test_create_verify_roundtrip_and_determinism(self):
        priv, pub = self.make_ed25519_pair()
        out1 = self.dir / "ed1.json"
        proc = self.run_tool("create", "--image", self.image, "--slot", "A",
                             "--version", "2.0.0-rc1+build",
                             "--ed25519-private-key", priv, "--out", out1)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        self.assertEqual(proc.stdout, b"")
        obj = json.loads(out1.read_text(encoding="utf-8"))
        self.assertEqual(obj["slot"], "A")
        self.assertEqual(obj["version"], "2.0.0-rc1+build")
        self.assertEqual(obj["signature"]["alg"], "ed25519")
        self.assertEqual(len(base64.b64decode(obj["signature"]["value"], validate=True)), 64)
        der = subprocess.run(
            ["openssl", "pkey", "-pubin", "-in", str(pub), "-outform", "DER"],
            check=True, capture_output=True).stdout
        self.assertEqual(obj["signature"]["key_id"], hashlib.sha256(der).hexdigest())

        out2 = self.dir / "ed2.json"
        proc = self.run_tool("create", "--image", self.image, "--slot", "A",
                             "--version", "2.0.0-rc1+build",
                             "--ed25519-private-key", priv, "--out", out2)
        self.assertEqual(proc.returncode, 0)
        self.assertEqual(out1.read_bytes(), out2.read_bytes())

        proc = self.run_tool("verify", "--manifest", out1, "--image", self.image,
                             "--slot", "A", "--ed25519-public-key", pub, "--json")
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        result = json.loads(proc.stdout.decode("ascii"))
        self.assertEqual(result["schema"], RESULT_SCHEMA)
        self.assertEqual(result["alg"], "ed25519")
        self.assertEqual(result["slot"], "A")
        proc = self.run_tool("verify", "--manifest", out1, "--image", self.image,
                             "--slot", "A", "--ed25519-public-key", pub)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        self.assertIn("alg=ed25519", proc.stdout.decode("ascii"))

    def test_wrong_slot_wrong_key_and_key_confusion_fail_closed(self):
        priv, pub = self.make_ed25519_pair("good")
        _, bad_pub = self.make_ed25519_pair("bad")
        manifest = self.dir / "ed.json"
        proc = self.run_tool("create", "--image", self.image, "--slot", "B",
                             "--version", "1.0.0", "--ed25519-private-key", priv,
                             "--out", manifest)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        self.assertEqual(self.run_tool(
            "verify", "--manifest", manifest, "--image", self.image,
            "--slot", "A", "--ed25519-public-key", pub).returncode, 1)
        self.assertEqual(self.run_tool(
            "verify", "--manifest", manifest, "--image", self.image,
            "--slot", "B", "--ed25519-public-key", bad_pub).returncode, 1)
        self.assertEqual(self.run_tool(
            "verify", "--manifest", manifest, "--image", self.image,
            "--slot", "B", "--hmac-key-file", self.hkey).returncode, 1)
        self.assertEqual(self.run_tool(
            "verify", "--manifest", manifest, "--image", self.image,
            "--slot", "B", "--ed25519-public-key", self.image).returncode, 1)
        self.assertEqual(self.run_tool(
            "create", "--image", self.image, "--slot", "B", "--version", "1",
            "--ed25519-private-key", self.dir / "missing.pem",
            "--out", self.dir / "nope.json").returncode, 1)
        self.assertFalse((self.dir / "nope.json").exists())

    def test_missing_openssl_fails_closed(self):
        priv, pub = self.make_ed25519_pair()
        manifest = self.dir / "ed.json"
        proc = self.run_tool("create", "--image", self.image, "--slot", "B",
                             "--version", "1", "--ed25519-private-key", priv,
                             "--out", manifest)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        proc = self.run_tool("verify", "--manifest", manifest, "--image", self.image,
                             "--slot", "B", "--ed25519-public-key", pub,
                             env={"OPENSSL": "/nonexistent/openssl"})
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(proc.stdout, b"")
        self.assertIn(b"openssl", proc.stderr.lower())
        missing = self.dir / "missing-ed.json"
        proc = self.run_tool("create", "--image", self.image, "--slot", "B",
                             "--version", "1", "--ed25519-private-key", priv,
                             "--out", missing,
                             env={"OPENSSL": "/nonexistent/openssl"})
        self.assertEqual(proc.returncode, 1)
        self.assertFalse(missing.exists())


class TamperTests(Base):
    def test_tampered_manifest_body_and_signature_fail_closed(self):
        _, original = self.make_manifest()

        def write_json(name, obj):
            path = self.dir / name
            path.write_text(json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n",
                            encoding="utf-8")
            return path

        def mutated(name, fn):
            obj = json.loads(json.dumps(original))
            fn(obj)
            return write_json(name + ".json", obj)

        cases = [
            ("version", mutated("version", lambda o: o.__setitem__("version", "9.9.9")), "B"),
            ("slot", mutated("slot", lambda o: o.__setitem__("slot", "A")), "A"),
            ("length", mutated("length", lambda o: o["image"].__setitem__(
                "byte_length", o["image"]["byte_length"] + 1)), "B"),
            ("sha", mutated("sha", lambda o: o["image"].__setitem__(
                "sha256", ("0" if o["image"]["sha256"][0] != "0" else "1")
                + o["image"]["sha256"][1:])), "B"),
            ("name", mutated("name", lambda o: o["image"].__setitem__("name", "other.bin")), "B"),
            ("extra", mutated("extra", lambda o: o.__setitem__("extra", 1)), "B"),
            ("alg", mutated("alg", lambda o: o["signature"].__setitem__("alg", "ed25519")), "B"),
            ("keyid", mutated("keyid", lambda o: o["signature"].__setitem__(
                "key_id", ("0" if o["signature"]["key_id"][0] != "0" else "1")
                + o["signature"]["key_id"][1:])), "B"),
            ("sig", mutated("sig", lambda o: o["signature"].__setitem__(
                "value", base64.b64encode(b"\x00" * 32).decode("ascii"))), "B"),
        ]
        for name, path, slot in cases:
            with self.subTest(case=name):
                proc = self.verify(path, slot=slot, json_out=True)
                self.assertEqual(proc.returncode, 1)
                self.assertEqual(proc.stdout, b"")
                self.assertEqual(json.loads(proc.stderr.decode("ascii"))["error_type"], "Fail")
        no_sig = json.loads(json.dumps(original))
        del no_sig["signature"]
        proc = self.verify(write_json("nosig.json", no_sig), json_out=True)
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(proc.stdout, b"")

    def test_missing_truncated_extra_and_bit_flipped_images_fail_closed(self):
        manifest, _ = self.make_manifest()
        valid = self.verify(manifest)
        self.assertEqual(valid.returncode, 0, valid.stderr.decode("utf-8", "replace"))

        corrupted = self.dir / "flipped.bin"
        data = bytearray(self.payload)
        data[len(data) // 2] ^= 0x01
        corrupted.write_bytes(bytes(data))
        truncated = self.dir / "truncated.bin"
        truncated.write_bytes(self.payload[:-1])
        appended = self.dir / "appended.bin"
        appended.write_bytes(self.payload + b"X")
        missing = self.dir / "missing.bin"
        directory = self.dir / "dir-image"
        directory.mkdir()
        for name, image in [("flipped", corrupted), ("truncated", truncated),
                            ("appended", appended), ("missing", missing),
                            ("directory", directory)]:
            with self.subTest(image=name):
                proc = self.verify(manifest, image=image)
                self.assertEqual(proc.returncode, 1)
                self.assertEqual(proc.stdout, b"")
                self.assertNotEqual(proc.stderr, b"")
                proc = self.verify(manifest, image=image, json_out=True)
                self.assertEqual(proc.returncode, 1)
                self.assertEqual(proc.stdout, b"")
                self.assertIn("error", json.loads(proc.stderr.decode("ascii")))
        # The original image still verifies; no verification side effects.
        self.assertEqual(self.verify(manifest).returncode, 0)

    def test_duplicate_keys_malformed_and_schema_violations_fail_closed(self):
        manifest, original = self.make_manifest()
        raw = manifest.read_bytes()
        dup = b'{"schema":"a2ota/manifest/1",' + raw
        bad_inputs = [
            ("duplicate-key", dup),
            ("malformed-json", b"{"),
            ("non-utf8", b"\xff\xfe\x00"),
            ("json-list", b"[]"),
            ("nonfinite", raw.replace(b'"byte_length":4099',
                                      b'"byte_length":NaN')),
            ("oversize", b" " * (MAX_MANIFEST_BYTES + 1)),
        ]
        for name, data in bad_inputs:
            with self.subTest(case=name):
                path = self.dir / (name + ".json")
                path.write_bytes(data)
                proc = self.verify(path, json_out=True)
                self.assertEqual(proc.returncode, 1)
                self.assertEqual(proc.stdout, b"")
                self.assertIn("error", json.loads(proc.stderr.decode("ascii")))

        def schema_case(name, fn):
            obj = json.loads(json.dumps(original))
            fn(obj)
            path = self.dir / (name + ".json")
            path.write_text(json.dumps(obj, sort_keys=True, separators=(",", ":")),
                            encoding="utf-8")
            proc = self.verify(path, json_out=True)
            self.assertEqual(proc.returncode, 1, name)
            self.assertEqual(proc.stdout, b"", name)
            self.assertEqual(json.loads(proc.stderr.decode("ascii"))["error_type"],
                             "Fail", name)

        schema_cases = [
            ("bad-schema", lambda o: o.__setitem__("schema", "other/1")),
            ("missing-key", lambda o: o.pop("version")),
            ("slot-c", lambda o: o.__setitem__("slot", "C")),
            ("slot-lower", lambda o: o.__setitem__("slot", "a")),
            ("version-empty", lambda o: o.__setitem__("version", "")),
            ("version-space", lambda o: o.__setitem__("version", "bad version")),
            ("version-long", lambda o: o.__setitem__("version", "1" * 65)),
            ("version-unicode", lambda o: o.__setitem__("version", "1.0-\u00e9")),
            ("image-extra", lambda o: o["image"].__setitem__("extra", 1)),
            ("length-bool", lambda o: o["image"].__setitem__("byte_length", True)),
            ("length-negative", lambda o: o["image"].__setitem__("byte_length", -1)),
            ("length-float", lambda o: o["image"].__setitem__("byte_length", 1.0)),
            ("length-string", lambda o: o["image"].__setitem__("byte_length", "4099")),
            ("length-over", lambda o: o["image"].__setitem__(
                "byte_length", MAX_IMAGE_BYTES + 1)),
            ("sha-upper", lambda o: o["image"].__setitem__(
                "sha256", o["image"]["sha256"].upper())),
            ("sha-short", lambda o: o["image"].__setitem__("sha256", "ab")),
            ("name-empty", lambda o: o["image"].__setitem__("name", "")),
            ("name-traversal", lambda o: o["image"].__setitem__("name", "../x")),
            ("name-slash", lambda o: o["image"].__setitem__("name", "a/b")),
            ("name-unicode", lambda o: o["image"].__setitem__("name", "caf\u00e9")),
            ("sig-extra", lambda o: o["signature"].__setitem__("extra", 1)),
            ("sig-alg", lambda o: o["signature"].__setitem__("alg", "rsa")),
            ("sig-keyid-upper", lambda o: o["signature"].__setitem__(
                "key_id", o["signature"]["key_id"].upper())),
            ("sig-base64", lambda o: o["signature"].__setitem__("value", "not base64")),
            ("sig-length", lambda o: o["signature"].__setitem__(
                "value", base64.b64encode(b"x" * 31).decode("ascii"))),
            ("sig-padding", lambda o: o["signature"].__setitem__(
                "value", o["signature"]["value"].rstrip("="))),
        ]
        for name, fn in schema_cases:
            with self.subTest(case=name):
                schema_case(name, fn)


class CreateValidationTests(Base):
    def test_invalid_slot_version_name_and_image_rejected(self):
        cases = [
            ("slot-c", ["create", "--image", self.image, "--slot", "C",
                        "--version", "1", "--hmac-key-file", self.hkey]),
            ("slot-lower", ["create", "--image", self.image, "--slot", "a",
                            "--version", "1", "--hmac-key-file", self.hkey]),
            ("version-empty", ["create", "--image", self.image, "--slot", "A",
                               "--version", "", "--hmac-key-file", self.hkey]),
            ("version-space", ["create", "--image", self.image, "--slot", "A",
                               "--version", "bad version", "--hmac-key-file", self.hkey]),
            ("version-long", ["create", "--image", self.image, "--slot", "A",
                              "--version", "1" * 65, "--hmac-key-file", self.hkey]),
            ("missing-image", ["create", "--image", self.dir / "nope.bin",
                               "--slot", "A", "--version", "1",
                               "--hmac-key-file", self.hkey]),
            ("dir-image", ["create", "--image", self.dir, "--slot", "A",
                           "--version", "1", "--hmac-key-file", self.hkey]),
            ("bad-image-name", ["create", "--image", self.image, "--slot", "A",
                                "--version", "1", "--hmac-key-file", self.hkey,
                                "--image-name", "../evil.bin"]),
        ]
        for name, args in cases:
            with self.subTest(case=name):
                out = self.dir / ("out-" + name + ".json")
                proc = self.run_tool(*(args + ["--out", out]))
                self.assertEqual(proc.returncode, 1, name)
                self.assertFalse(out.exists(), name)

    def test_invalid_keys_output_errors_and_usage_exit_codes(self):
        too_short = self.dir / "short.key"
        too_short.write_bytes(bytes(15))
        too_long = self.dir / "long.key"
        too_long.write_bytes(bytes(4097))
        bad_ed = self.dir / "bad.pem"
        bad_ed.write_text("not a key", encoding="ascii")
        out = self.dir / "should-not-exist.json"
        bad = [
            ["create", "--image", self.image, "--slot", "A", "--version", "1",
             "--hmac-key-file", self.dir / "missing.key", "--out", out],
            ["create", "--image", self.image, "--slot", "A", "--version", "1",
             "--hmac-key-file", too_short, "--out", out],
            ["create", "--image", self.image, "--slot", "A", "--version", "1",
             "--hmac-key-file", too_long, "--out", out],
            ["create", "--image", self.image, "--slot", "A", "--version", "1",
             "--ed25519-private-key", bad_ed, "--out", out],
            ["create", "--image", self.image, "--slot", "A", "--version", "1",
             "--hmac-key-file", self.hkey, "--out",
             self.dir / "no-such-dir" / "manifest.json"],
            ["create", "--image", self.image, "--slot", "A", "--version", "1",
             "--hmac-key-file", self.hkey, "--out", self.dir],
        ]
        for args in bad:
            with self.subTest(args=args[0]):
                proc = self.run_tool(*args)
                self.assertEqual(proc.returncode, 1, proc.stderr.decode("utf-8", "replace"))
        self.assertFalse(out.exists())
        self.assertEqual(list(self.dir.glob(".a2ota-manifest.*")), [])

        manifest, _ = self.make_manifest()
        usage_cases = [
            ["bogus"],
            [],
            ["create", "--image", self.image, "--slot", "A", "--version", "1"],
            ["create", "--image", self.image, "--slot", "A", "--version", "1",
             "--hmac-key-file", self.hkey, "--ed25519-private-key", bad_ed],
            ["verify", "--manifest", manifest, "--image", self.image, "--slot", "A"],
            ["verify", "--manifest", manifest, "--image", self.image, "--slot", "A",
             "--hmac-key-file", self.hkey, "--ed25519-public-key", bad_ed],
        ]
        for args in usage_cases:
            with self.subTest(usage=args):
                self.assertEqual(self.run_tool(*args).returncode, 2)

    def test_create_output_collision_and_atomic_symlink_guards(self):
        img_copy = self.dir / "image-copy.bin"
        img_copy.write_bytes(self.payload)
        proc = self.create_hmac(image=img_copy, out=img_copy)
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(proc.stdout, b"")
        self.assertNotIn(b"Traceback", proc.stderr)
        self.assertIn(b"refusing to overwrite input image", proc.stderr)
        self.assertEqual(img_copy.read_bytes(), self.payload)

        key_copy = self.dir / "hmac-copy.key"
        key_copy.write_bytes(self.hmac_key)
        proc = self.create_hmac(key=key_copy, out=key_copy)
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(proc.stdout, b"")
        self.assertNotIn(b"Traceback", proc.stderr)
        self.assertIn(b"refusing to overwrite input HMAC key", proc.stderr)
        self.assertEqual(key_copy.read_bytes(), self.hmac_key)

        proc = self.create_hmac(out="")
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(proc.stdout, b"")
        self.assertIn(b"--out must be a non-empty path", proc.stderr)

        victim = self.dir / "victim.txt"
        victim.write_text("safe", encoding="ascii")
        link = self.dir / "out-link.json"
        os.symlink(victim, link)
        proc = self.create_hmac(out=link)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        self.assertEqual(victim.read_text(encoding="ascii"), "safe")
        self.assertFalse(os.path.islink(link))
        self.assertEqual(json.loads(link.read_text(encoding="ascii"))["schema"],
                         SCHEMA)
        self.assertEqual(list(self.dir.glob(".a2ota-manifest.*")), [])


if __name__ == "__main__":
    unittest.main()
