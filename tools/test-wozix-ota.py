#!/usr/bin/env python3
"""HOST tests for wozix signed A/B OTA guest design tooling (A2-2192).

Covers the fixed golden vectors, canonical host-oracle verification,
deterministic regeneration, tamper rejection, the full A/B lifecycle FSM
against vector BCB snapshots, exhaustive boot_select equivalence, atomic
refusals, keyring integration, corrupt-BCB handling and the scenario CLI.

HOST only: no MAME, no Docker, no card/serial access.  All temporary files
live under TemporaryDirectory and are removed before exit.
"""
import ast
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
import warnings
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "tools"
VECTOR_FILE = ROOT / "tests" / "vectors" / "wozix-ota" / "vectors.json"
VECTOR_SHA_PIN = "a9796deb72171e05f8a0a3df633ed8aea210be0da7190bb78b00dc839735353f"
VECTOR_BYTES_PIN = 76605


def _load(name, filename):
    spec = importlib.util.spec_from_file_location(name, TOOLS / filename)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


su = _load("wozix_sysupdate", "wozix-sysupdate.py")
up = _load("wozix_update", "wozix-update.py")
fsm = _load("wozix_ota_fsm", "wozix-ota-fsm.py")
ota_vec = _load("wozix_ota_vectors", "wozix-ota-vectors.py")


def run_cmd(args, timeout=120):
    return subprocess.run([sys.executable, "-I", "-B"] + args,
                          capture_output=True, text=True, timeout=timeout)


class OtaTestBase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.vec_bytes = VECTOR_FILE.read_bytes()
        cls.vec = json.loads(cls.vec_bytes.decode("ascii"))
        cls.tmp = tempfile.TemporaryDirectory(prefix="a2-2192-test.")
        cls.tmp_path = Path(cls.tmp.name)
        cls.addClassCleanup(cls.tmp.cleanup)
        warnings.filterwarnings("ignore", category=ResourceWarning,
                                message="unclosed file")
        cls.pub = cls.tmp_path / "release.pub"
        cls.pub.write_text(cls.vec["key"]["pubkey_pem"], encoding="ascii")
        cls.manifest_paths = {}
        for name, m in cls.vec["manifests"].items():
            mod = up if name == "manifest1_v1" else su
            p = cls.tmp_path / (name + ".json")
            p.write_bytes(ota_vec._canonical_bytes(mod, m))
            cls.manifest_paths[name] = p
        cls.image_paths = {}
        for name, info in cls.vec["images"].items():
            p = cls.tmp_path / (name + ".hdv")
            ota_vec.build_image(p, info["recipe"])
            cls.image_paths[name] = p
        cls.snaps = cls.vec["bcb_snapshots"]


class TestVectors(OtaTestBase):
    def test_committed_vector_pin_and_summary(self):
        self.assertEqual(len(self.vec_bytes), VECTOR_BYTES_PIN)
        self.assertEqual(hashlib.sha256(self.vec_bytes).hexdigest(), VECTOR_SHA_PIN)
        summary = ota_vec.verify_vectors(self.vec)
        self.assertEqual(summary, {"images": 2, "manifests": 3,
                                   "bcb_snapshots": 7, "lifecycle_steps": 12})
        self.assertEqual(self.vec["schema"], "wozix-ota-vectors/1")
        self.assertEqual(self.vec["key"]["key_id"],
                         "31b40a6895876c13e8cc3ec163179120d0050a78865722a2c57ff0ccc55f815e")

    def test_vectors_cli_verify(self):
        p = run_cmd([str(TOOLS / "wozix-ota-vectors.py"), "verify",
                     "--file", str(VECTOR_FILE)])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("wozix-ota-vectors: PASS", p.stdout)
        self.assertIn("file_sha256=" + VECTOR_SHA_PIN, p.stdout)
        self.assertIn("images=2 manifests=3 bcb_snapshots=7 lifecycle_steps=12",
                      p.stdout)

    def test_generate_is_byte_reproducible(self):
        out1 = self.tmp_path / "regen1.json"
        out2 = self.tmp_path / "regen2.json"
        for out in (out1, out2):
            p = run_cmd([str(TOOLS / "wozix-ota-vectors.py"), "generate",
                         "--out", str(out)], timeout=180)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIn("wozix-ota-vectors: generated", p.stdout)
        self.assertEqual(out1.read_bytes(), self.vec_bytes)
        self.assertEqual(out2.read_bytes(), self.vec_bytes)

    def test_verify_rejects_every_vector_mutation(self):
        def mutate(fn):
            v = copy.deepcopy(self.vec)
            fn(v)
            return v

        cases = {
            "manifest2 body":
                lambda v: v["manifests"]["manifest2_v2B"]["release"].__setitem__("rollback_index", 3),
            "manifest2 signature":
                lambda v: v["manifests"]["manifest2_v2B"]["signature"].__setitem__(
                    "value", base64.b64encode(b"\0" * 64).decode("ascii")),
            "manifest2 chunk":
                lambda v: v["manifests"]["manifest2_v2B"]["chunks"].__setitem__(0, "0" * 64),
            "manifest1 version":
                lambda v: v["manifests"]["manifest1_v1"]["release"].__setitem__("version", "9.9"),
            "key id":
                lambda v: v["key"].__setitem__("key_id", "0" * 64),
            "key seed":
                lambda v: v["key"].__setitem__("seed", "different-seed"),
            "image recipe":
                lambda v: v["images"]["v2"]["recipe"].__setitem__("seed", "tampered"),
            "image digest":
                lambda v: v["images"]["v2"].__setitem__("sha256", "0" * 64),
            "bcb snapshot":
                lambda v: v["bcb_snapshots"].__setitem__(
                    "rollbackA", v["bcb_snapshots"]["rollbackA"][:-1] + "0"),
            "bcb pin":
                lambda v: v["pins"]["bcb"].__setitem__("commitB", "0" * 64),
            "manifest pin":
                lambda v: v["pins"].__setitem__("manifest2_v2B_sha256", "0" * 64),
            "lifecycle expect":
                lambda v: v["lifecycle"]["commit"][4].__setitem__("expect", "ok"),
            "lifecycle snapshot":
                lambda v: v["lifecycle"]["rollback"][2].__setitem__("bcb", "rollbackA"),
            "lifecycle unknown snapshot":
                lambda v: v["lifecycle"]["rollback"][2].__setitem__("bcb", "missing"),
            "unknown top key":
                lambda v: v.__setitem__("extra", 1),
            "missing top key":
                lambda v: v.pop("key"),
        }
        for label, fn in cases.items():
            with self.subTest(label=label):
                with self.assertRaises(ota_vec.VectorError):
                    ota_vec.verify_vectors(mutate(fn))
        # Representative CLI tamper paths: manifest signature and BCB CRC.
        for label, fn in (("manifest", cases["manifest2 signature"]),
                          ("bcb", cases["bcb snapshot"])):
            with self.subTest(cli=label):
                pth = self.tmp_path / ("tamper-" + label + ".json")
                pth.write_text(json.dumps(mutate(fn), sort_keys=True,
                                          separators=(",", ":")), encoding="ascii")
                p = run_cmd([str(TOOLS / "wozix-ota-vectors.py"), "verify",
                             "--file", str(pth)])
                self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
                self.assertIn("wozix-ota-vectors: FAIL", p.stderr)

    def test_vectors_cli_error_paths(self):
        p = run_cmd([str(TOOLS / "wozix-ota-vectors.py"), "verify",
                     "--file", str(self.tmp_path / "missing.json")])
        self.assertEqual(p.returncode, 1)
        p = run_cmd([str(TOOLS / "wozix-ota-vectors.py"), "verify"])
        self.assertEqual(p.returncode, 2)
        p = run_cmd([str(TOOLS / "wozix-ota-vectors.py"), "bogus"])
        self.assertEqual(p.returncode, 2)
        bad = self.tmp_path / "badjson.json"
        bad.write_text("{not json", encoding="ascii")
        p = run_cmd([str(TOOLS / "wozix-ota-vectors.py"), "verify",
                     "--file", str(bad)])
        self.assertEqual(p.returncode, 1)
        self.assertIn("not valid JSON", p.stderr)


class TestFsm(OtaTestBase):
    def test_boot_select_exhaustive_matches_canonical(self):
        checked = 0
        for active in (0, 1):
            for state_a in range(4):
                for state_b in range(4):
                    for tries_a in range(4):
                        for tries_b in range(4):
                            for minr in (0, 2):
                                for rbi_a in (0, 1, 3):
                                    for rbi_b in (0, 1, 3):
                                        bcb = {
                                            "active": active,
                                            "booted": su.BOOTED_NONE,
                                            "min_rollback": minr,
                                            "slots": [
                                                {"state": state_a, "tries": tries_a,
                                                 "rbi": rbi_a, "sha256": "11" * 32},
                                                {"state": state_b, "tries": tries_b,
                                                 "rbi": rbi_b, "sha256": "22" * 32},
                                            ],
                                        }
                                        bcanon = copy.deepcopy(bcb)
                                        sel = su.boot_select(bcanon)
                                        dev = fsm.Device(bcb)
                                        try:
                                            su.validate_bcb_metadata(bcb)
                                            metadata_ok = True
                                        except su.Fail:
                                            metadata_ok = False
                                        if not metadata_ok:
                                            before = su.bcb_pack(bcb)
                                            with self.assertRaises(fsm.FsmError):
                                                dev.boot()
                                            self.assertEqual(dev.bcb_bytes(), before)
                                            checked += 1
                                            continue
                                        ev = dev.boot()
                                        want = None if sel is None else su.SLOTS[sel]
                                        self.assertEqual(ev["selected"], want)
                                        self.assertEqual(dev.bcb_bytes(),
                                                         su.bcb_pack(bcanon))
                                        self.assertEqual(ev["recovery"], sel is None)
                                        checked += 1
        self.assertEqual(checked, 2 * 4 * 4 * 4 * 4 * 2 * 3 * 3)

    def test_rollback_lifecycle_matches_snapshots(self):
        dev = fsm.Device.initial("A")
        self.assertEqual(dev.bcb_hex(), self.snaps["initA"])
        self.assertEqual(dev.invariants(), [])
        dev.stage(self.manifest_paths["manifest2_v2B"],
                  self.image_paths["v2"], "B", pub=str(self.pub))
        self.assertEqual(dev.bcb_hex(), self.snaps["stagedB"])
        self.assertEqual(dev.view()["slots"]["B"]["state"], "pending")
        self.assertEqual(dev.view()["slots"]["B"]["tries"], 3)
        for step, label in ((1, "boot1B"), (2, "boot2B"), (3, "boot3B")):
            ev = dev.boot()
            self.assertEqual(ev["selected"], "B")
            self.assertEqual(ev["tries"]["B"], 3 - step)
            self.assertEqual(dev.bcb_hex(), self.snaps[label])
            self.assertEqual(dev.invariants(), [])
        ev = dev.boot()
        self.assertEqual(ev["selected"], "A")
        self.assertTrue(ev["recovery"] is False)
        self.assertEqual(dev.view()["slots"]["B"]["state"], "bad")
        self.assertEqual(dev.bcb_hex(), self.snaps["rollbackA"])
        self.assertEqual(dev.invariants(), [])
        # Booting the restored active A is stable and byte-idempotent.
        before = dev.bcb_hex()
        self.assertEqual(dev.boot()["selected"], "A")
        self.assertEqual(dev.bcb_hex(), before)

    def test_commit_anti_rollback_and_atomic_refusals(self):
        dev = fsm.Device.initial("A")
        # Nothing booted at all.
        with self.assertRaisesRegex(fsm.FsmError, "nothing booted"):
            dev.commit()
        self.assertEqual(dev.bcb_hex(), self.snaps["initA"])
        # Staged but not booted.
        dev.stage(self.manifest_paths["manifest2_v2B"],
                  self.image_paths["v2"], "B", pub=str(self.pub))
        with self.assertRaisesRegex(fsm.FsmError, "nothing booted"):
            dev.commit()
        self.assertEqual(dev.bcb_hex(), self.snaps["stagedB"])
        self.assertEqual(dev.boot()["selected"], "B")
        ev = dev.commit()
        self.assertEqual(ev["result"], "ok")
        self.assertEqual(dev.bcb_hex(), self.snaps["commitB"])
        view = dev.view()
        self.assertEqual((view["active"], view["booted"], view["min_rollback"]),
                         ("B", "B", 2))
        self.assertEqual(view["slots"]["B"]["state"], "good")
        self.assertEqual(dev.invariants(), [])
        # Boot/commit of the already-active good slot are idempotent.
        before = dev.bcb_hex()
        self.assertEqual(dev.boot()["selected"], "B")
        self.assertEqual(dev.bcb_hex(), before)
        dev.commit()
        self.assertEqual(dev.bcb_hex(), before)

        def refused(path_like, slot, pub, need):
            before_hex = dev.bcb_hex()
            with self.assertRaisesRegex(fsm.FsmError, need):
                dev.stage(path_like, self.image_paths["v2"], slot, pub=pub)
            self.assertEqual(dev.bcb_hex(), before_hex)

        # Old rbi 1 is a valid signed manifest but a rollback now.
        refused(self.manifest_paths["manifest2_v1A"], "A", str(self.pub),
                "rollback refused")
        # Wrong slot binding.
        refused(self.manifest_paths["manifest2_v2B"], "A", str(self.pub),
                "wrong slot")
        # Active slot refusal.
        refused(self.manifest_paths["manifest2_v2B"], "B", str(self.pub),
                "active slot")
        # Wrong key refusal.
        other = self.tmp_path / "other.pem"
        other_pub = self.tmp_path / "other.pub"
        ota_vec._write_test_key("A2-2192-other-key", other, other_pub)
        refused(self.manifest_paths["manifest2_v2B"], "B", str(other_pub),
                "key_id does not match")
        # Image tamper is covered separately on a fresh device where the
        # rollback/slot rules do not fire before image hashing.

    def test_image_tamper_refused_without_bcb_change(self):
        dev = fsm.Device.initial("A")
        tampered = self.tmp_path / "v2-tampered.hdv"
        shutil.copyfile(self.image_paths["v2"], tampered)
        with open(tampered, "r+b") as fh:
            fh.seek(4_000_000)
            b = fh.read(1)[0]
            fh.seek(4_000_000)
            fh.write(bytes([b ^ 0xFF]))
        before = dev.bcb_hex()
        with self.assertRaises(fsm.FsmError):
            dev.stage(self.manifest_paths["manifest2_v2B"], tampered, "B",
                      pub=str(self.pub))
        self.assertEqual(dev.bcb_hex(), before)
        self.assertEqual(dev.view()["slots"]["B"]["state"], "empty")
        self.assertEqual(dev.invariants(), [])

    def test_corrupt_bcb_rejected(self):
        raw = bytes.fromhex(self.snaps["initA"])
        for label, bad in (
                ("short", raw[:-1]),
                ("crc", raw[:-1] + bytes([raw[-1] ^ 1])),
                ("magic", b"XZBC" + raw[4:]),
                ("version", raw[:4] + b"\x02" + raw[5:])):
            with self.subTest(label=label):
                with self.assertRaises(fsm.FsmError):
                    fsm.Device.from_bcb_bytes(bad)
        # Recompute CRC over a bad magic: still refused by header validation.
        bad = bytearray(raw)
        bad[0] = ord("X")
        bad[-4:] = zlib.crc32(bytes(bad[:-4])).to_bytes(4, "little")
        with self.assertRaises(fsm.FsmError):
            fsm.Device.from_bcb_bytes(bytes(bad))

    def test_bcb_metadata_enforced_on_load_and_operations(self):
        def slot(state, tries=0, rbi=0):
            return {"state": state, "tries": tries, "rbi": rbi, "sha256": "00" * 32}

        bad_pending = {
            "active": 0, "booted": su.BOOTED_NONE, "min_rollback": 1,
            "slots": [slot(su.ST_GOOD, rbi=1), slot(su.ST_PENDING, tries=3, rbi=0)],
        }
        raw = su.bcb_pack(bad_pending)
        with self.assertRaisesRegex(fsm.FsmError, "pending slot B rollback_index 0 < min_rollback 1"):
            fsm.Device.from_bcb_bytes(raw)
        dev = fsm.Device(bad_pending)
        self.assertTrue(any("pending slot B" in x for x in dev.invariants()))
        before = dev.bcb_hex()
        with self.assertRaisesRegex(fsm.FsmError, "pending slot B"):
            dev.commit()
        self.assertEqual(dev.bcb_hex(), before)
        with self.assertRaisesRegex(fsm.FsmError, "pending slot B"):
            dev.stage(self.manifest_paths["manifest2_v2B"],
                      self.image_paths["v2"], "B", pub=str(self.pub))
        self.assertEqual(dev.bcb_hex(), before)
        with self.assertRaisesRegex(fsm.FsmError, "pending slot B"):
            dev.boot()
        self.assertEqual(dev.bcb_hex(), before)
        bad_booted = {
            "active": 0, "booted": 1, "min_rollback": 0,
            "slots": [slot(su.ST_GOOD, rbi=0), slot(su.ST_BAD, rbi=0)],
        }
        with self.assertRaisesRegex(fsm.FsmError, "booted slot B is bad"):
            fsm.Device.from_bcb_bytes(su.bcb_pack(bad_booted))
        dev2 = fsm.Device(bad_booted)
        self.assertTrue(any("booted slot B is bad" in x for x in dev2.invariants()))
        before2 = dev2.bcb_hex()
        with self.assertRaisesRegex(fsm.FsmError, "booted slot B is bad"):
            dev2.boot()
        self.assertEqual(dev2.bcb_hex(), before2)

    def test_scenario_json_and_output_errors_clean(self):
        cases = [
            ("dup", '{"schema":"wozix-ota-sim/1","schema":"wozix-ota-sim/1",'
                    '"name":"dup","steps":[{"op":"boot","expect":"A"}]}',
             "duplicate JSON key"),
            ("nan", '{"schema":"wozix-ota-sim/1","name":NaN,'
                    '"steps":[{"op":"boot","expect":"A"}]}',
             "non-finite JSON constant"),
        ]
        for label, text, frag in cases:
            path = self.tmp_path / ("scenario-" + label + ".json")
            path.write_text(text, encoding="ascii")
            p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                         "--scenario", str(path)])
            with self.subTest(label=label):
                self.assertEqual(p.returncode, 2)
                self.assertEqual(p.stdout, "")
                self.assertIn(frag, p.stderr)
                self.assertNotIn("Traceback", p.stderr)
        bad_docs = [
            {"schema": "wozix-ota-sim/1", "name": "x", "steps": []},
            {"schema": "wozix-ota-sim/1", "name": "x",
             "steps": [{"op": "boot"}]},
            {"schema": "wozix-ota-sim/1", "name": "x",
             "steps": [{"op": "stage", "manifest": "m", "image": "i", "slot": "B"}]},
            {"schema": "wozix-ota-sim/1", "name": "x",
             "steps": [{"op": "stage", "manifest": "m", "image": "i",
                        "slot": "B", "pubkey": "p", "keyring": "k"}]},
            {"schema": "wozix-ota-sim/1", "name": "x",
             "steps": [{"op": "boot", "expect": "A", "extra": 1}]},
        ]
        for n, doc in enumerate(bad_docs):
            path = self.tmp_path / ("bad-schema-%d.json" % n)
            path.write_text(json.dumps(doc), encoding="ascii")
            p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                         "--scenario", str(path)])
            with self.subTest(n=n):
                self.assertEqual(p.returncode, 2)
                self.assertEqual(p.stdout, "")
                self.assertTrue(p.stderr.startswith("wozix-ota-fsm: scenario:"))
                self.assertNotIn("Traceback", p.stderr)
        good = self.tmp_path / "scenario-out.json"
        good.write_text(json.dumps({"schema": "wozix-ota-sim/1", "name": "out",
                                    "steps": [{"op": "boot", "expect": "A"}]}),
                        encoding="ascii")
        missing = self.tmp_path / "missing-dir" / "result.json"
        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(good), "--out", str(missing)])
        self.assertEqual(p.returncode, 2)
        self.assertEqual(p.stdout, "")
        self.assertTrue(p.stderr.startswith("wozix-ota-fsm: "))
        self.assertNotIn("Traceback", p.stderr)

        good_before = good.read_text(encoding="ascii")
        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(good), "--out", str(good)])
        self.assertEqual(p.returncode, 2)
        self.assertEqual(p.stdout, "")
        self.assertIn("refusing to overwrite --scenario", p.stderr)
        self.assertNotIn("Traceback", p.stderr)
        self.assertEqual(good.read_text(encoding="ascii"), good_before)

        victim = self.tmp_path / "victim.txt"
        victim.write_text("safe", encoding="ascii")
        legacy = Path(str(self.tmp_path / "legacy-result.json") + ".new")
        os.symlink(victim, legacy)
        out = self.tmp_path / "legacy-result.json"
        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(good), "--out", str(out)])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(victim.read_text(encoding="ascii"), "safe")
        self.assertTrue(os.path.islink(legacy))
        self.assertFalse(os.path.islink(out))
        self.assertIs(json.loads(out.read_text(encoding="ascii"))["passed"], True)

        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(good), "--out", ""])
        self.assertEqual(p.returncode, 2)
        self.assertEqual(p.stdout, "")
        self.assertIn("non-empty", p.stderr)
        self.assertNotIn("Traceback", p.stderr)

        huge = self.tmp_path / "huge-scenario.json"
        huge.write_bytes(b" " * (fsm.MAX_SCENARIO_BYTES + 1))
        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(huge)])
        self.assertEqual(p.returncode, 2)
        self.assertEqual(p.stdout, "")
        self.assertIn("exceeds", p.stderr)
        self.assertNotIn("Traceback", p.stderr)

    def test_invariants_detect_broken_states(self):
        dev = fsm.Device.initial("A")
        b = copy.deepcopy(dev.bcb)
        b["slots"][0]["state"] = su.ST_PENDING
        b["slots"][0]["tries"] = 3
        self.assertTrue(fsm.Device(b).invariants())
        b = copy.deepcopy(dev.bcb)
        b["slots"][0] = {"state": su.ST_PENDING, "tries": 3,
                         "rbi": 0, "sha256": "00" * 32}
        b["slots"][1] = {"state": su.ST_PENDING, "tries": 3,
                         "rbi": 2, "sha256": "00" * 32}
        inv = fsm.Device(b).invariants()
        self.assertIn("more than one pending slot", inv)
        self.assertTrue(inv)
        b = copy.deepcopy(dev.bcb)
        b["min_rollback"] = 5
        self.assertIn("min_rollback 5 != active rbi 0", fsm.Device(b).invariants())
        b = copy.deepcopy(dev.bcb)
        b["slots"][0]["tries"] = 2
        self.assertIn("active slot A is not good/tries=0",
                      fsm.Device(b).invariants())
        b = copy.deepcopy(dev.bcb)
        b["slots"][0]["tries"] = 4
        with self.assertRaises(fsm.FsmError):
            fsm.Device(b)

    def test_keyring_stage_and_revocation(self):
        tmp = tempfile.TemporaryDirectory(prefix="a2-2192-kr.")
        self.addCleanup(tmp.cleanup)
        t = Path(tmp.name)
        pub = t / "release.pub"
        pub.write_text(self.vec["key"]["pubkey_pem"], encoding="ascii")
        kr_path = t / "keyring.json"
        rec = su.key_record_from_file(str(pub), "active")
        kr = {"schema": su.KEYRING_SCHEMA, "product": su.PRODUCT, "keys": [rec]}
        su.write_keyring(str(kr_path), kr)
        dev = fsm.Device.initial("A")
        dev.stage(self.manifest_paths["manifest2_v2B"],
                  self.image_paths["v2"], "B", keyring=str(kr_path))
        self.assertEqual(dev.bcb_hex(), self.snaps["stagedB"])
        # Revoking the key blocks staging before any BCB mutation.
        rec["status"] = "revoked"
        su.write_keyring(str(kr_path), kr)
        dev2 = fsm.Device.initial("A")
        before = dev2.bcb_hex()
        with self.assertRaisesRegex(fsm.FsmError, "revoked"):
            dev2.stage(self.manifest_paths["manifest2_v2B"],
                       self.image_paths["v2"], "B", keyring=str(kr_path))
        self.assertEqual(dev2.bcb_hex(), before)
        # A keyring without the manifest key is unknown, not silently trusted.
        other_pem = t / "other.pem"
        other_pub = t / "other.pub"
        ota_vec._write_test_key("A2-2192-keyring-other", other_pem, other_pub)
        rec2 = su.key_record_from_file(str(other_pub), "active")
        su.write_keyring(str(kr_path), {"schema": su.KEYRING_SCHEMA,
                                       "product": su.PRODUCT, "keys": [rec2]})
        with self.assertRaisesRegex(fsm.FsmError, "not in the trusted keyring"):
            dev2.stage(self.manifest_paths["manifest2_v2B"],
                       self.image_paths["v2"], "B", keyring=str(kr_path))
        self.assertEqual(dev2.bcb_hex(), before)

    def test_cli_scenario_success(self):
        scenario = self.tmp_path / "scenario-ok.json"
        result_path = self.tmp_path / "scenario-ok-result.json"
        doc = {
            "schema": "wozix-ota-sim/1",
            "name": "rollback-then-commit",
            "active": "A",
            "steps": [
                {"op": "stage", "manifest": "manifest2_v2B.json",
                 "image": "v2.hdv", "slot": "B", "pubkey": "release.pub",
                 "expect": "ok"},
                {"op": "boot", "expect": "B"},
                {"op": "boot", "expect": "B"},
                {"op": "boot", "expect": "B"},
                {"op": "boot", "expect": "A"},
                {"op": "stage", "manifest": "manifest2_v2B.json",
                 "image": "v2.hdv", "slot": "B", "pubkey": "release.pub",
                 "expect": "ok"},
                {"op": "boot", "expect": "B"},
                {"op": "commit", "expect": "ok"},
            ],
        }
        scenario.write_text(json.dumps(doc), encoding="ascii")
        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(scenario), "--out", str(result_path)])
        self.assertEqual(p.returncode, 0, p.stderr)
        res = json.loads(result_path.read_text(encoding="ascii"))
        self.assertEqual(res["schema"], "wozix-ota-sim-result/1")
        self.assertTrue(res["passed"])
        self.assertIsNone(res["failed_step"])
        self.assertEqual(len(res["steps"]), 8)
        self.assertEqual(res["final"]["bcb_hex"], self.snaps["commitB"])
        self.assertEqual(res["final"]["invariants"], [])
        self.assertEqual(res["final"]["view"]["active"], "B")
        self.assertEqual(res["final"]["view"]["min_rollback"], 2)
        # stdout mode produces the same deterministic payload.
        p2 = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                      "--scenario", str(scenario)])
        self.assertEqual(p2.returncode, 0, p2.stderr)
        self.assertEqual(json.loads(p2.stdout), res)

    def test_cli_scenario_failure_and_input_errors(self):
        scenario = self.tmp_path / "scenario-fail.json"
        doc = {"schema": "wozix-ota-sim/1", "name": "wrong-expect",
               "steps": [{"op": "boot", "expect": "B"}]}
        scenario.write_text(json.dumps(doc), encoding="ascii")
        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(scenario)])
        self.assertEqual(p.returncode, 1)
        res = json.loads(p.stdout)
        self.assertFalse(res["passed"])
        self.assertEqual(res["failed_step"], 0)
        self.assertEqual(res["steps"][0]["actual"], "A")
        bad_schema = self.tmp_path / "scenario-bad.json"
        bad_schema.write_text(json.dumps({"schema": "wrong"}), encoding="ascii")
        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(bad_schema)])
        self.assertEqual(p.returncode, 2)
        bad_json = self.tmp_path / "scenario-badjson.json"
        bad_json.write_text("{nope", encoding="ascii")
        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(bad_json)])
        self.assertEqual(p.returncode, 2)
        p = run_cmd([str(TOOLS / "wozix-ota-fsm.py"), "simulate",
                     "--scenario", str(self.tmp_path / "missing.json")])
        self.assertEqual(p.returncode, 2)


class TestHygiene(unittest.TestCase):
    def test_compile_ast_and_paths(self):
        files = [TOOLS / "wozix-ota-fsm.py", TOOLS / "wozix-ota-vectors.py",
                 TOOLS / "test-wozix-ota.py"]
        forbidden_imports = {"socket", "ssl", "urllib", "http", "requests",
                             "ftplib", "telnetlib", "asyncio", "multiprocessing"}
        for path in files:
            src = path.read_text(encoding="utf-8")
            compile(src, str(path), "exec")
            tree = ast.parse(src)
            roots = set()
            for node in ast.walk(tree):
                if isinstance(node, ast.Import):
                    roots.update(a.name.split(".")[0] for a in node.names)
                elif isinstance(node, ast.ImportFrom) and node.module:
                    roots.add(node.module.split(".")[0])
                if isinstance(node, ast.Attribute) and node.attr in (
                        "SkipTest", "skipTest", "skipUnless", "skipIf"):
                    self.fail("%s uses %s" % (path.name, node.attr))
            self.assertFalse(roots & forbidden_imports,
                             "%s imports %s" % (path.name, roots & forbidden_imports))
        doc = (ROOT / "docs" / "architecture" / "wozix-ota-guest.md").read_text(encoding="utf-8")
        for rel in ("wozix-update-ota.md", "wozix-sysupdate-ab.md",
                    "wozix-ota-ab.md", "wozix-ota-key-rotation.md"):
            self.assertIn(rel, doc)
            self.assertTrue((ROOT / "docs" / "architecture" / rel).is_file())
        for rel in ("tools/wozix-ota-fsm.py", "tools/wozix-ota-vectors.py",
                    "tests/vectors/wozix-ota/vectors.json"):
            self.assertIn(rel, doc)
            self.assertTrue((ROOT / rel).is_file())


if __name__ == "__main__":
    unittest.main()
