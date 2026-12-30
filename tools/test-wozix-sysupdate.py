#!/usr/bin/env python3
"""Unit tests for tools/wozix-sysupdate.py (A2-2071, extends A2-2039).

The shell suite scripts/test-wozix-sysupdate.sh covers the CLI end to end;
this file covers the pure-host functions directly: canonical signing body,
manifest schema validation, BCB pack/unpack integrity, the boot_select
A/B decision matrix, and Ed25519 sign/verify via the openssl backend.
HOST only: no MAME, no serial devices, no card writes. Temp files live in
a TemporaryDirectory that cleans itself up.
"""
import base64
import copy
import hashlib
import importlib.util
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "wozix-sysupdate.py")
spec = importlib.util.spec_from_file_location("wozix_sysupdate", TOOL)
su = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = su
spec.loader.exec_module(su)
ST_EMPTY, ST_PENDING, ST_GOOD, ST_BAD = su.ST_EMPTY, su.ST_PENDING, su.ST_GOOD, su.ST_BAD

OPENSSL = shutil.which(os.environ.get("OPENSSL", "openssl")) is not None


def valid_manifest(slot="B", rbi=2):
    return {
        "schema": su.SCHEMA,
        "product": su.PRODUCT,
        "release": {"commit": "1" * 40, "source_date_epoch": 1766100000,
                    "rollback_index": rbi, "version": "2.0"},
        "target": {"device": su.DEVICE, "slot": slot},
        "image": {"size": su.IMAGE_SIZE, "sha256": "ab" * 32},
        "chunk_size": su.CHUNK_SIZE,
        "chunks": ["cd" * 32] * su.NCHUNKS,
        "signature": {"alg": "ed25519", "key_id": "ef" * 32,
                      "value": base64.b64encode(b"\0" * 64).decode()},
    }


def slot(state=su.ST_GOOD, tries=0, rbi=0, sha="00" * 32):
    return {"state": state, "tries": tries, "rbi": rbi, "sha256": sha}


def bcb(active=0, slota=None, slotb=None, minrb=0, booted=su.BOOTED_NONE):
    return {"active": active, "booted": booted, "min_rollback": minrb,
            "slots": [slota if slota is not None else slot(ST_EMPTY),
                      slotb if slotb is not None else slot(ST_EMPTY)]}


class CanonicalTests(unittest.TestCase):
    def test_key_order_irrelevant(self):
        a, b = {"x": 1, "y": [1, 2]}, {"y": [1, 2], "x": 1}
        self.assertEqual(su.canonical(a), su.canonical(b))

    def test_compact_separators_ascii(self):
        self.assertEqual(su.canonical({"x": 1}), b'{"x":1}')

    def test_signed_body_excludes_signature_only(self):
        m = valid_manifest()
        body = json.loads(su.signed_body(m))
        self.assertNotIn("signature", body)
        self.assertEqual(set(body), set(m) - {"signature"})

    def test_signed_body_deterministic_under_signature_change(self):
        m = valid_manifest()
        m2 = copy.deepcopy(m)
        m2["signature"]["value"] = base64.b64encode(b"\xff" * 64).decode()
        self.assertEqual(su.signed_body(m), su.signed_body(m2))


class SchemaTests(unittest.TestCase):
    def assertBad(self, m, frag=None):
        with self.assertRaises(su.Fail) as cm:
            su.validate_schema(m)
        if frag:
            self.assertIn(frag, str(cm.exception))

    def test_valid_passes(self):
        su.validate_schema(valid_manifest())

    def test_valid_without_optional_version(self):
        m = valid_manifest()
        del m["release"]["version"]
        su.validate_schema(m)

    def test_unknown_top_key(self):
        m = valid_manifest(); m["extra"] = 1
        self.assertBad(m, "unknown keys")

    def test_missing_top_key(self):
        m = valid_manifest(); del m["image"]
        self.assertBad(m, "missing keys")

    def test_unknown_release_key(self):
        m = valid_manifest(); m["release"]["extra"] = 1
        self.assertBad(m, "unknown keys")

    def test_bool_is_not_u32(self):
        m = valid_manifest(); m["release"]["rollback_index"] = True
        self.assertBad(m, "u32")

    def test_negative_and_huge_rbi(self):
        m = valid_manifest(); m["release"]["rollback_index"] = -1
        self.assertBad(m, "u32")
        m = valid_manifest(); m["release"]["source_date_epoch"] = 2 ** 32
        self.assertBad(m, "u32")

    def test_bad_commit_forms(self):
        for bad in ("1" * 39, "1" * 41, "A" * 40, "g" * 40, 123):
            m = valid_manifest(); m["release"]["commit"] = bad
            self.assertBad(m, "40 lowercase hex")

    def test_unit1_device_refused(self):
        m = valid_manifest(); m["target"]["device"] = "unit1"
        self.assertBad(m, "drive4")

    def test_bad_slot(self):
        m = valid_manifest(); m["target"]["slot"] = "C"
        self.assertBad(m, "slot must be A or B")

    def test_wrong_chunk_count(self):
        m = valid_manifest(); m["chunks"] = m["chunks"][:-1]
        self.assertBad(m, "chunks must be exactly")

    def test_nonhex_chunk(self):
        m = valid_manifest(); m["chunks"][3] = "zz" * 32
        self.assertBad(m, "chunks must be exactly")

    def test_wrong_image_size_and_hash(self):
        m = valid_manifest(); m["image"]["size"] = 123
        self.assertBad(m, "image.size")
        m = valid_manifest(); m["image"]["sha256"] = "AB" * 32
        self.assertBad(m, "image.size")

    def test_wrong_chunk_size(self):
        m = valid_manifest(); m["chunk_size"] = 512
        self.assertBad(m, "chunk_size")

    def test_wrong_alg_and_schema(self):
        m = valid_manifest(); m["signature"]["alg"] = "rsa"
        self.assertBad(m, "ed25519")
        m = valid_manifest(); m["schema"] = "wozix-sysupdate/manifest/1"
        self.assertBad(m, "schema/product")

    def test_signature_unknown_key(self):
        m = valid_manifest(); m["signature"]["extra"] = 1
        self.assertBad(m, "unknown keys")

    def test_strict_types_anchors_signature_and_version(self):
        cases = [
            ("size_float", lambda m: m["image"].__setitem__("size", float(su.IMAGE_SIZE)),
             "image.size"),
            ("sha_newline", lambda m: m["image"].__setitem__("sha256", "ab" * 32 + "\n"),
             "image.size"),
            ("chunk_size_float", lambda m: m.__setitem__("chunk_size", float(su.CHUNK_SIZE)),
             "chunk_size"),
            ("commit_int", lambda m: m["release"].__setitem__("commit", int("1" * 40)),
             "40 lowercase hex"),
            ("commit_newline", lambda m: m["release"].__setitem__("commit", "1" * 40 + "\n"),
             "40 lowercase hex"),
            ("chunk_newline", lambda m: m["chunks"].__setitem__(0, "cd" * 32 + "\n"),
             "chunks must be exactly"),
            ("key_id_int", lambda m: m["signature"].__setitem__("key_id", 123),
             "signature.key_id"),
            ("key_id_newline", lambda m: m["signature"].__setitem__("key_id", "ef" * 32 + "\n"),
             "signature.key_id"),
            ("sig_value_int", lambda m: m["signature"].__setitem__("value", 5),
             "signature.value"),
            ("sig_value_short", lambda m: m["signature"].__setitem__(
                "value", base64.b64encode(b"\0" * 3).decode()), "signature.value"),
            ("version_int", lambda m: m["release"].__setitem__("version", 5),
             "version"),
            ("version_empty", lambda m: m["release"].__setitem__("version", ""),
             "version"),
        ]
        for label, mutate, frag in cases:
            m = valid_manifest()
            mutate(m)
            with self.subTest(label=label):
                self.assertBad(m, frag)

    def test_load_manifest_rejects_duplicate_and_nonfinite_json(self):
        raw = su.canonical(valid_manifest()).decode("ascii")
        cases = [
            ("dup", raw.replace('"product":"wozix"',
                                '"product":"wozix","product":"wozix"', 1),
             "duplicate JSON key"),
            ("nan", raw.replace('"source_date_epoch":1766100000',
                                '"source_date_epoch":NaN', 1),
             "non-finite JSON constant"),
        ]
        with tempfile.TemporaryDirectory() as d:
            for label, text, frag in cases:
                path = os.path.join(d, label + ".json")
                with open(path, "w", encoding="ascii") as fh:
                    fh.write(text)
                with self.subTest(label=label):
                    with self.assertRaises(su.Fail) as cm:
                        su.load_manifest(path)
                    self.assertIn("not valid JSON", str(cm.exception))
                    self.assertIn(frag, str(cm.exception))

    def test_signature_value_must_be_canonical_base64(self):
        m = valid_manifest()
        value = m["signature"]["value"]
        noncanonical = value[:-3] + "B=="
        self.assertEqual(base64.b64decode(noncanonical, validate=True),
                         base64.b64decode(value, validate=True))
        m["signature"]["value"] = noncanonical
        self.assertBad(m, "canonical base64")

    def test_load_manifest_size_bound(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "huge.json")
            with open(path, "wb") as fh:
                fh.write(b" " * (su.MAX_MANIFEST_BYTES + 1))
            with self.assertRaises(su.Fail) as cm:
                su.load_manifest(path)
            self.assertIn("exceeds", str(cm.exception))


class BcbTests(unittest.TestCase):
    def test_pack_unpack_roundtrip(self):
        b = bcb(active=1, slota=slot(su.ST_GOOD, rbi=3, sha="aa" * 32),
                slotb=slot(su.ST_PENDING, tries=2, rbi=5, sha="bb" * 32),
                minrb=3, booted=1)
        raw = su.bcb_pack(b)
        self.assertEqual(len(raw), su.BCB_SIZE)
        self.assertEqual(su.bcb_unpack(raw), b)

    def test_crc_flip_rejected(self):
        raw = bytearray(su.bcb_pack(bcb(active=0, slota=slot())))
        raw[40] ^= 0x01
        with self.assertRaises(su.Fail) as cm:
            su.bcb_unpack(bytes(raw))
        self.assertIn("CRC32", str(cm.exception))

    def test_truncated_and_oversized_rejected(self):
        raw = su.bcb_pack(bcb())
        with self.assertRaises(su.Fail):
            su.bcb_unpack(raw[:-1])
        with self.assertRaises(su.Fail):
            su.bcb_unpack(raw + b"\0")

    def _repack(self, mutate):
        """pack, mutate bytes, then fix CRC so the header/slot checks fire."""
        raw = bytearray(su.bcb_pack(bcb(active=0, slota=slot(su.ST_GOOD))))
        mutate(raw)
        raw[-4:] = struct.pack("<I", zlib.crc32(bytes(raw[:-4])) & 0xFFFFFFFF)
        return bytes(raw)

    def test_bad_magic_rejected_after_crc_fix(self):
        raw = self._repack(lambda r: r.__setitem__(slice(0, 4), b"XXXX"))
        with self.assertRaises(su.Fail) as cm:
            su.bcb_unpack(raw)
        self.assertIn("header invalid", str(cm.exception))

    def test_bad_version_rejected_after_crc_fix(self):
        raw = self._repack(lambda r: r.__setitem__(4, 99))
        with self.assertRaises(su.Fail) as cm:
            su.bcb_unpack(raw)
        self.assertIn("header invalid", str(cm.exception))

    def test_tries_above_max_rejected(self):
        def mut(r):
            off = su.HDR.size + 1  # slot A tries byte
            r[off] = su.MAX_TRIES + 1
        with self.assertRaises(su.Fail) as cm:
            su.bcb_unpack(self._repack(mut))
        self.assertIn("invalid", str(cm.exception))

    def test_unknown_slot_state_rejected(self):
        def mut(r):
            r[su.HDR.size] = 9
        with self.assertRaises(su.Fail):
            su.bcb_unpack(self._repack(mut))

    def test_view_names(self):
        v = su.bcb_view(bcb(active=0, slota=slot(su.ST_GOOD),
                            slotb=slot(su.ST_BAD, tries=0, rbi=2)))
        self.assertEqual(v["active"], "A")
        self.assertIsNone(v["booted"])
        self.assertEqual(v["slots"]["B"]["state"], "bad")


class BootSelectTests(unittest.TestCase):
    def test_pending_tried_until_tries_exhausted_then_rolled_back(self):
        b = bcb(active=0, slota=slot(su.ST_GOOD, rbi=1),
                slotb=slot(su.ST_PENDING, tries=3, rbi=2))
        seen = [su.boot_select(b) for _ in range(3)]
        self.assertEqual(seen, [1, 1, 1])
        self.assertEqual(b["slots"][1]["tries"], 0)
        # next boot: pending exhausted -> BAD, fall back to active GOOD
        self.assertEqual(su.boot_select(b), 0)
        self.assertEqual(b["slots"][1]["state"], su.ST_BAD)
        self.assertEqual(b["booted"], 0)

    def test_active_good_boots_when_no_pending(self):
        b = bcb(active=1, slota=slot(su.ST_EMPTY), slotb=slot(su.ST_GOOD, rbi=2))
        self.assertEqual(su.boot_select(b), 1)

    def test_other_good_boots_when_active_bad(self):
        b = bcb(active=0, slota=slot(su.ST_BAD), slotb=slot(su.ST_GOOD, rbi=2))
        self.assertEqual(su.boot_select(b), 1)

    def test_no_bootable_slot_refuses(self):
        b = bcb(active=0, slota=slot(su.ST_BAD), slotb=slot(su.ST_EMPTY))
        self.assertIsNone(su.boot_select(b))
        self.assertEqual(b["booted"], su.BOOTED_NONE)

    def test_good_below_min_rollback_not_selected(self):
        b = bcb(active=0, slota=slot(su.ST_GOOD, rbi=1), minrb=2)
        self.assertIsNone(su.boot_select(b))

    def test_pending_exhausted_and_other_bad_refuses(self):
        b = bcb(active=0, slota=slot(su.ST_BAD),
                slotb=slot(su.ST_PENDING, tries=0, rbi=2))
        self.assertIsNone(su.boot_select(b))
        self.assertEqual(b["slots"][1]["state"], su.ST_BAD)

    def test_pending_preferred_over_active_good(self):
        b = bcb(active=0, slota=slot(su.ST_GOOD, rbi=1),
                slotb=slot(su.ST_PENDING, tries=1, rbi=2))
        self.assertEqual(su.boot_select(b), 1)
        self.assertEqual(b["slots"][1]["tries"], 0)


class HashImageTests(unittest.TestCase):
    def test_wrong_size_refused_before_hashing(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "x.hdv")
            with open(p, "wb") as fh:
                fh.write(b"\0" * 1024)
            with self.assertRaises(su.Fail) as cm:
                su.hash_image(p)
            self.assertIn("expected %d" % su.IMAGE_SIZE, str(cm.exception))


def mkkey(seed_text, path):
    seed = hashlib.sha256(seed_text.encode()).digest()
    der = bytes.fromhex("302e020100300506032b657004220420") + seed
    openssl = os.environ.get("OPENSSL", "openssl")
    p = subprocess.run([openssl, "pkey", "-inform", "DER", "-outform", "PEM"],
                       input=der, check=True, capture_output=True)
    with open(path, "wb") as fh:
        fh.write(p.stdout)
    pub = path[:-4] + ".pub"
    subprocess.run([openssl, "pkey", "-in", path, "-pubout", "-out", pub],
                   check=True, capture_output=True)
    return path, pub


@unittest.skipUnless(OPENSSL, "openssl not available")
class Ed25519Tests(unittest.TestCase):
    def setUp(self):
        self._td = tempfile.TemporaryDirectory()
        self.addCleanup(self._td.cleanup)
        d = self._td.name
        self.rel, self.rel_pub = mkkey("release-seed", os.path.join(d, "rel.pem"))
        self.evil, self.evil_pub = mkkey("attacker-seed", os.path.join(d, "evil.pem"))

    def test_sign_verify_roundtrip(self):
        sig = su.ed_sign(self.rel, b"manifest-body")
        self.assertEqual(len(sig), 64)
        self.assertTrue(su.ed_verify(self.rel_pub, b"manifest-body", sig))

    def test_tampered_payload_fails(self):
        sig = su.ed_sign(self.rel, b"manifest-body")
        self.assertFalse(su.ed_verify(self.rel_pub, b"manifest-bodx", sig))

    def test_wrong_key_fails(self):
        sig = su.ed_sign(self.rel, b"manifest-body")
        self.assertFalse(su.ed_verify(self.evil_pub, b"manifest-body", sig))

    def test_key_id_stable_and_key_specific(self):
        self.assertEqual(su.key_id(self.rel_pub), su.key_id(self.rel_pub))
        self.assertNotEqual(su.key_id(self.rel_pub), su.key_id(self.evil_pub))

    def test_verify_manifest_end_to_end(self):
        d = self._td.name
        img = os.path.join(d, "img.hdv")
        chunk = hashlib.sha256(b"chunk").digest() * 2048  # 64 KiB
        with open(img, "wb") as fh:
            for _ in range(su.NCHUNKS):
                fh.write(chunk)
        whole, chunks = su.hash_image(img)
        m = valid_manifest(slot="B", rbi=2)
        m["image"]["sha256"] = whole
        m["chunks"] = chunks
        m["signature"] = {"alg": "ed25519", "key_id": su.key_id(self.rel_pub),
                          "value": ""}
        sig = su.ed_sign(self.rel, su.signed_body(m))
        m["signature"]["value"] = base64.b64encode(sig).decode()
        su.validate_schema(m)
        # happy path + wrong slot + rollback + active-slot staging refusals
        self.assertEqual(su.verify_manifest(m, img, "B", self.rel_pub), whole)
        with self.assertRaises(su.Fail):
            su.verify_manifest(m, img, "A", self.rel_pub)
        dev = bcb(active=0, slota=slot(su.ST_GOOD, rbi=3), minrb=3)
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, img, "B", self.rel_pub, dev)
        self.assertIn("rollback refused", str(cm.exception))
        dev2 = bcb(active=1, slotb=slot(su.ST_GOOD, rbi=2), minrb=2)
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, img, "B", self.rel_pub, dev2)
        self.assertIn("active slot", str(cm.exception))
        m_bad = copy.deepcopy(m)
        m_bad["signature"]["value"] = 5
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m_bad, img, "B", self.rel_pub)
        self.assertIn("signature.value", str(cm.exception))
        bad_bcb = bcb(active=0, slota=slot(su.ST_GOOD, rbi=2), minrb=1)
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, img, "B", self.rel_pub, bad_bcb)
        self.assertIn("min_rollback", str(cm.exception))
        # tampered body after signing
        m2 = copy.deepcopy(m)
        m2["release"]["rollback_index"] = 99
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m2, img, "B", self.rel_pub)
        self.assertIn("signature invalid", str(cm.exception))


class KeyringSchemaTests(unittest.TestCase):
    @staticmethod
    def rec(seed=1, status="active"):
        der = su.ED25519_SPKI_PREFIX + bytes([seed & 0xFF]) * 32
        return {"key_id": hashlib.sha256(der).hexdigest(),
                "pubkey": base64.b64encode(der).decode("ascii"),
                "status": status}

    def kr(self, *records):
        return {"schema": su.KEYRING_SCHEMA, "product": su.PRODUCT,
                "keys": list(records)}

    def assertBad(self, kr, frag):
        with self.assertRaises(su.Fail) as cm:
            su.validate_keyring(kr)
        self.assertIn(frag, str(cm.exception))

    def test_valid_and_canonical_write_is_deterministic(self):
        a, b = self.rec(1), self.rec(2, "retired")
        kr = self.kr(a, b)
        su.validate_keyring(kr)
        self.assertEqual(su.keyring_find(kr, a["key_id"]), a)
        self.assertIsNone(su.keyring_find(kr, "0" * 64))
        with tempfile.TemporaryDirectory() as d:
            p1, p2 = os.path.join(d, "k1.json"), os.path.join(d, "k2.json")
            su.write_keyring(p1, self.kr(b, a))
            su.write_keyring(p2, self.kr(a, b))
            with open(p1, "rb") as f1, open(p2, "rb") as f2:
                raw1, raw2 = f1.read(), f2.read()
            self.assertEqual(raw1, raw2)
            loaded = su.load_keyring(p1)
            self.assertEqual(su.canonical(loaded) + b"\n", raw1)
            view = su.keyring_view(loaded)
            self.assertEqual([(x["key_id"], x["status"]) for x in view["keys"]],
                             sorted([(a["key_id"], "active"),
                                     (b["key_id"], "retired")]))

    def test_closed_schema_top_and_key_fields(self):
        kr = self.kr(self.rec())
        kr["extra"] = 1
        self.assertBad(kr, "unknown keys")
        kr = self.kr(self.rec())
        del kr["product"]
        self.assertBad(kr, "missing keys")
        kr = self.kr(self.rec())
        kr["keys"][0]["extra"] = 1
        self.assertBad(kr, "unknown keys")
        kr = self.kr(self.rec())
        del kr["keys"][0]["status"]
        self.assertBad(kr, "missing keys")

    def test_schema_product_and_nonempty_keys(self):
        kr = self.kr(self.rec()); kr["schema"] = "wozix-sysupdate/keyring/2"
        self.assertBad(kr, "schema/product mismatch")
        kr = self.kr(self.rec()); kr["product"] = "other"
        self.assertBad(kr, "schema/product mismatch")
        self.assertBad(self.kr(), "non-empty list")
        kr = self.kr(self.rec()); kr["keys"] = "nope"
        self.assertBad(kr, "non-empty list")

    def test_duplicate_key_id_and_bad_status(self):
        a = self.rec()
        self.assertBad(self.kr(a, copy.deepcopy(a)), "duplicate key_id")
        self.assertBad(self.kr(self.rec(status="enabled")), "status must be")

    def test_bad_key_id_pubkey_and_der(self):
        kr = self.kr(self.rec()); kr["keys"][0]["key_id"] = "AB" * 32
        self.assertBad(kr, "key_id must be 64 lowercase hex")
        kr = self.kr(self.rec()); kr["keys"][0]["pubkey"] = "!!!"
        self.assertBad(kr, "not valid base64")
        kr = self.kr(self.rec()); kr["keys"][0]["pubkey"] = "AAAA"
        self.assertBad(kr, "not an Ed25519 SPKI key")
        kr = self.kr(self.rec())
        bad_der = b"X" * len(su.ED25519_SPKI_PREFIX) + bytes(32)
        kr["keys"][0]["pubkey"] = base64.b64encode(bad_der).decode("ascii")
        kr["keys"][0]["key_id"] = hashlib.sha256(bad_der).hexdigest()
        self.assertBad(kr, "not an Ed25519 SPKI key")
        kr = self.kr(self.rec()); kr["keys"][0]["key_id"] = "0" * 64
        self.assertBad(kr, "key_id does not equal")

    def test_pubkey_must_be_canonical_base64(self):
        rec = self.rec()
        value = rec["pubkey"]
        alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
        idx = alphabet.index(value[-2])
        step = 1 if idx % 4 < 3 else -1
        noncanonical = value[:-2] + alphabet[idx + step] + value[-1]
        self.assertEqual(base64.b64decode(noncanonical, validate=True),
                         base64.b64decode(value, validate=True))
        rec["pubkey"] = noncanonical
        self.assertBad(self.kr(rec), "canonical base64")

    def test_bad_json_file(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "k.json")
            with open(p, "wb") as fh:
                fh.write(b"not json")
            with self.assertRaises(su.Fail) as cm:
                su.load_keyring(p)
            self.assertIn("not valid JSON", str(cm.exception))

    def test_load_keyring_rejects_duplicate_and_nonfinite_json(self):
        raw = su.canonical(self.kr(self.rec())).decode("ascii")
        cases = [
            ("dup", raw.replace('"product":"wozix"',
                                '"product":"wozix","product":"wozix"', 1),
             "duplicate JSON key"),
            ("nan", raw.replace('"keys":', '"keys":NaN,"ignored":', 1),
             "non-finite JSON constant"),
        ]
        with tempfile.TemporaryDirectory() as d:
            for label, text, frag in cases:
                path = os.path.join(d, label + ".json")
                with open(path, "w", encoding="ascii") as fh:
                    fh.write(text)
                with self.subTest(label=label):
                    with self.assertRaises(su.Fail) as cm:
                        su.load_keyring(path)
                    self.assertIn("not valid JSON", str(cm.exception))
                    self.assertIn(frag, str(cm.exception))


class AtomicWriteTests(unittest.TestCase):
    @staticmethod
    def rb(path):
        with open(path, "rb") as fh:
            return fh.read()

    def test_failed_replace_preserves_target_and_cleans_temp(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "out.bin")
            with open(path, "wb") as fh:
                fh.write(b"old")
            real_replace = su.os.replace

            def refuse(src, dst):
                raise OSError("simulated rename failure")

            su.os.replace = refuse
            try:
                with self.assertRaises(OSError):
                    su.atomic_write_bytes(path, b"new")
            finally:
                su.os.replace = real_replace
            self.assertEqual(self.rb(path), b"old")
            self.assertEqual(os.listdir(d), ["out.bin"])
            su.atomic_write_bytes(path, b"new")
            self.assertEqual(self.rb(path), b"new")
            self.assertEqual(os.stat(path).st_mode & 0o777, 0o644)
            self.assertEqual(os.listdir(d), ["out.bin"])

    def test_legacy_new_symlink_cannot_redirect_bcb_or_keyring(self):
        with tempfile.TemporaryDirectory() as d:
            cases = [
                ("bcb.bin", lambda p: su.bcb_write(
                    p, bcb(active=0, slota=slot(su.ST_GOOD)))),
                ("kr.json", lambda p: su.write_keyring(
                    p, {"schema": su.KEYRING_SCHEMA, "product": su.PRODUCT,
                        "keys": [KeyringSchemaTests.rec(7)]})),
            ]
            for i, (name, writer) in enumerate(cases):
                sub = os.path.join(d, str(i))
                os.makedirs(sub)
                victim = os.path.join(sub, "victim")
                with open(victim, "wb") as fh:
                    fh.write(b"safe")
                target = os.path.join(sub, name)
                legacy = target + ".new"
                os.symlink(victim, legacy)
                writer(target)
                self.assertEqual(self.rb(victim), b"safe")
                self.assertTrue(os.path.islink(legacy))
                self.assertFalse(os.path.islink(target))
                self.assertEqual(sorted(os.listdir(sub)),
                                 sorted(["victim", name, name + ".new"]))

    def test_output_symlink_is_replaced_without_touching_target(self):
        with tempfile.TemporaryDirectory() as d:
            victim = os.path.join(d, "victim")
            with open(victim, "wb") as fh:
                fh.write(b"safe")
            out = os.path.join(d, "out.json")
            os.symlink(victim, out)
            su.atomic_write_bytes(out, b"new")
            self.assertEqual(self.rb(victim), b"safe")
            self.assertFalse(os.path.islink(out))
            self.assertEqual(self.rb(out), b"new")
            self.assertEqual(sorted(os.listdir(d)), ["out.json", "victim"])


@unittest.skipUnless(OPENSSL, "openssl not available")
class KeyringEd25519Tests(unittest.TestCase):
    def setUp(self):
        self._td = tempfile.TemporaryDirectory()
        self.addCleanup(self._td.cleanup)
        self.d = self._td.name
        self.rel, self.rel_pub = mkkey("release-seed", os.path.join(self.d, "rel.pem"))
        self.next, self.next_pub = mkkey("next-seed", os.path.join(self.d, "next.pem"))
        self.other, self.other_pub = mkkey("other-seed", os.path.join(self.d, "other.pem"))
        self.img = os.path.join(self.d, "img.hdv")
        chunk = hashlib.sha256(b"keyring-test-chunk").digest() * 2048
        with open(self.img, "wb") as fh:
            for _ in range(su.NCHUNKS):
                fh.write(chunk)
        self.kr_path = os.path.join(self.d, "keyring.json")

    def write_kr(self, *pairs):
        kr = {"schema": su.KEYRING_SCHEMA, "product": su.PRODUCT,
              "keys": [su.key_record_from_file(pub, status) for pub, status in pairs]}
        su.write_keyring(self.kr_path, kr)
        return su.load_keyring(self.kr_path)

    def signed(self, key_path, slot="B", rbi=2):
        pub = key_path[:-4] + ".pub"
        whole, chunks = su.hash_image(self.img)
        m = valid_manifest(slot=slot, rbi=rbi)
        m["image"]["sha256"] = whole
        m["chunks"] = chunks
        m["signature"]["key_id"] = su.key_id(pub)
        m["signature"]["value"] = base64.b64encode(
            su.ed_sign(key_path, su.signed_body(m))).decode("ascii")
        su.validate_schema(m)
        return m

    def run_tool(self, *args):
        return subprocess.run([sys.executable, TOOL] + list(args),
                              capture_output=True, text=True)

    def test_active_and_retired_verify_revoked_and_unknown_refused(self):
        m = self.signed(self.rel)
        active = self.write_kr((self.rel_pub, "active"))
        self.assertEqual(su.verify_manifest(m, self.img, "B", keyring=active),
                         m["image"]["sha256"])
        retired = self.write_kr((self.rel_pub, "retired"))
        self.assertEqual(su.verify_manifest(m, self.img, "B", keyring=retired),
                         m["image"]["sha256"])
        revoked = self.write_kr((self.rel_pub, "revoked"))
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, self.img, "B", keyring=revoked)
        self.assertIn("revoked", str(cm.exception))
        unknown_kr = self.write_kr((self.next_pub, "active"))
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, self.img, "B", keyring=unknown_kr)
        self.assertIn("not in the trusted keyring", str(cm.exception))
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, self.img, "B")
        self.assertIn("exactly one of pubkey or keyring", str(cm.exception))
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, self.img, "B", self.rel_pub, keyring=active)
        self.assertIn("exactly one of pubkey or keyring", str(cm.exception))

    def test_keyring_path_still_enforces_sig_slot_and_image(self):
        m = self.signed(self.rel)
        kr = self.write_kr((self.rel_pub, "active"))
        tampered = copy.deepcopy(m)
        tampered["release"]["rollback_index"] = 99
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(tampered, self.img, "B", keyring=kr)
        self.assertIn("signature invalid", str(cm.exception))
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, self.img, "A", keyring=kr)
        self.assertIn("wrong slot", str(cm.exception))
        good_manifest = os.path.join(self.d, "good.json")
        with open(good_manifest, "wb") as fh:
            fh.write(su.canonical(m) + b"\n")
        bad = self.write_kr((self.rel_pub, "active"))
        bad["keys"] = []
        with self.assertRaises(su.Fail):
            su.verify_manifest(m, self.img, "B", keyring=bad)
        # malformed keyring file fails closed at the CLI too
        with open(self.kr_path, "wb") as fh:
            fh.write(b"{}")
        p = self.run_tool("verify", "--manifest", good_manifest, "--image", self.img,
                          "--slot", "B", "--keyring", self.kr_path)
        self.assertEqual(p.returncode, 1)
        self.assertIn("keyring", p.stderr)

    def test_cli_rotation_revocation_and_pack_gate(self):
        kr = self.kr_path
        p = self.run_tool("keyring-init", "--pubkey", self.rel_pub, "--out", kr)
        self.assertEqual(p.returncode, 0, p.stderr)
        shown = self.run_tool("keyring-show", "--keyring", kr)
        self.assertEqual(shown.returncode, 0, shown.stderr)
        view = json.loads(shown.stdout)
        rel_id = su.key_id(self.rel_pub)
        next_id = su.key_id(self.next_pub)
        self.assertEqual(view["keys"], [{"key_id": rel_id, "status": "active"}])

        old_manifest = os.path.join(self.d, "old.json")
        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "1" * 40, "--source-date-epoch", "1766100000",
                          "--rollback-index", "2", "--signing-key", self.rel,
                          "--keyring", kr, "--out", old_manifest)
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.run_tool("verify", "--manifest", old_manifest, "--image", self.img,
                          "--slot", "B", "--keyring", kr)
        self.assertEqual(p.returncode, 0, p.stderr)

        p = self.run_tool("keyring-rotate", "--keyring", kr, "--pubkey", self.next_pub)
        self.assertEqual(p.returncode, 0, p.stderr)
        view = json.loads(self.run_tool("keyring-show", "--keyring", kr).stdout)
        self.assertEqual({x["key_id"]: x["status"] for x in view["keys"]},
                         {rel_id: "retired", next_id: "active"})
        # old release still verifies under a retired key; it cannot sign new releases.
        p = self.run_tool("verify", "--manifest", old_manifest, "--image", self.img,
                          "--slot", "B", "--keyring", kr)
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "2" * 40, "--source-date-epoch", "1766100100",
                          "--rollback-index", "3", "--signing-key", self.rel,
                          "--keyring", kr, "--out", os.path.join(self.d, "x.json"))
        self.assertEqual(p.returncode, 1)
        self.assertIn("retired, not active", p.stderr)

        new_manifest = os.path.join(self.d, "new.json")
        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "2" * 40, "--source-date-epoch", "1766100100",
                          "--rollback-index", "3", "--signing-key", self.next,
                          "--keyring", kr, "--out", new_manifest)
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.run_tool("verify", "--manifest", new_manifest, "--image", self.img,
                          "--slot", "B", "--keyring", kr)
        self.assertEqual(p.returncode, 0, p.stderr)

        p = self.run_tool("keyring-revoke", "--keyring", kr, "--key-id", rel_id)
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.run_tool("verify", "--manifest", old_manifest, "--image", self.img,
                          "--slot", "B", "--keyring", kr)
        self.assertEqual(p.returncode, 1)
        self.assertIn("revoked", p.stderr)
        p = self.run_tool("verify", "--manifest", new_manifest, "--image", self.img,
                          "--slot", "B", "--keyring", kr)
        self.assertEqual(p.returncode, 0, p.stderr)

        p = self.run_tool("keyring-revoke", "--keyring", kr, "--key-id", next_id)
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "3" * 40, "--source-date-epoch", "1766100200",
                          "--rollback-index", "4", "--signing-key", self.next,
                          "--keyring", kr, "--out", os.path.join(self.d, "y.json"))
        self.assertEqual(p.returncode, 1)
        self.assertIn("revoked, not active", p.stderr)

    def test_cli_add_bcb_stage_and_usage_errors(self):
        kr = self.kr_path
        self.assertEqual(self.run_tool("keyring-init", "--pubkey", self.rel_pub,
                                       "--out", kr).returncode, 0)
        p = self.run_tool("keyring-add", "--keyring", kr,
                          "--pubkey", self.other_pub, "--status", "retired")
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.run_tool("keyring-add", "--keyring", kr, "--pubkey", self.rel_pub)
        self.assertEqual(p.returncode, 1)
        self.assertIn("already in keyring", p.stderr)
        p = self.run_tool("keyring-rotate", "--keyring", kr, "--pubkey", self.rel_pub)
        self.assertEqual(p.returncode, 1)
        p = self.run_tool("keyring-revoke", "--keyring", kr, "--key-id", "0" * 64)
        self.assertEqual(p.returncode, 1)
        self.assertIn("not found", p.stderr)

        manifest = os.path.join(self.d, "m.json")
        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "4" * 40, "--source-date-epoch", "1766100300",
                          "--rollback-index", "5", "--signing-key", self.rel,
                          "--keyring", kr, "--out", manifest)
        self.assertEqual(p.returncode, 0, p.stderr)
        # Rotate rel -> retired so CLI verify/bcb-stage accept a retired key.
        p = self.run_tool("keyring-rotate", "--keyring", kr, "--pubkey", self.next_pub)
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.run_tool("verify", "--manifest", manifest, "--image", self.img,
                          "--slot", "B", "--keyring", kr)
        self.assertEqual(p.returncode, 0, p.stderr)
        bcb = os.path.join(self.d, "bcb.bin")
        self.assertEqual(self.run_tool("bcb-init", "--out", bcb, "--active", "A").returncode, 0)
        p = self.run_tool("bcb-stage", "--bcb", bcb, "--manifest", manifest,
                          "--image", self.img, "--slot", "B", "--keyring", kr)
        self.assertEqual(p.returncode, 0, p.stderr)
        # Revoking the retired key blocks verification and a fresh stage.
        self.assertEqual(self.run_tool("keyring-revoke", "--keyring", kr,
                                       "--key-id", su.key_id(self.rel_pub)).returncode, 0)
        p = self.run_tool("bcb-stage", "--bcb", bcb, "--manifest", manifest,
                          "--image", self.img, "--slot", "B", "--keyring", kr)
        self.assertEqual(p.returncode, 1)
        self.assertIn("revoked", p.stderr)
        # pubkey and keyring are mutually exclusive; neither is a usage error.
        p = self.run_tool("verify", "--manifest", manifest, "--image", self.img,
                          "--slot", "B")
        self.assertEqual(p.returncode, 2)
        p = self.run_tool("verify", "--manifest", manifest, "--image", self.img,
                          "--slot", "B", "--pubkey", self.rel_pub, "--keyring", kr)
        self.assertEqual(p.returncode, 2)



@unittest.skipUnless(OPENSSL, "openssl not available")
class AbOtaJsonHardeningTests(unittest.TestCase):
    """A2-2270/A2-2329: signed A/B OTA --json and rollback-metadata validation."""

    @classmethod
    def setUpClass(cls):
        cls._base = tempfile.TemporaryDirectory(prefix="a2-2270-ota-")
        cls.addClassCleanup(cls._base.cleanup)
        cls.rel, cls.rel_pub = mkkey("a2-2270-release",
                                     os.path.join(cls._base.name, "rel.pem"))
        cls.evil, cls.evil_pub = mkkey("a2-2270-attacker",
                                       os.path.join(cls._base.name, "evil.pem"))
        cls.img = os.path.join(cls._base.name, "img.hdv")
        chunk = hashlib.sha256(b"a2-2270-image-chunk").digest() * 2048
        with open(cls.img, "wb") as fh:
            for _ in range(su.NCHUNKS):
                fh.write(chunk)
        cls.whole, cls.chunks = su.hash_image(cls.img)

    def setUp(self):
        self._td = tempfile.TemporaryDirectory(prefix="case-", dir=self._base.name)
        self.addCleanup(self._td.cleanup)
        self.d = self._td.name

    def run_tool(self, *args):
        return subprocess.run([sys.executable, "-I", "-B", TOOL] + list(args),
                              capture_output=True, text=True)

    def pack(self, name, slot="B", rbi=2, commit="2" * 40,
             epoch="1766100000", key=None, json_out=True, extra=()):
        out = os.path.join(self.d, name)
        args = ["pack", "--image", self.img, "--slot", slot,
                "--commit", commit, "--source-date-epoch", epoch,
                "--rollback-index", str(rbi), "--signing-key", key or self.rel,
                "--out", out]
        if json_out:
            args.append("--json")
        args += list(extra)
        return out, self.run_tool(*args)

    def verify(self, manifest, slot="B", pub=None, keyring=None, bcb=None,
               json_out=True, extra=()):
        args = ["verify", "--manifest", manifest, "--image", self.img,
                "--slot", slot]
        if pub:
            args += ["--pubkey", pub]
        if keyring:
            args += ["--keyring", keyring]
        if bcb:
            args += ["--bcb", bcb]
        if json_out:
            args.append("--json")
        args += list(extra)
        return self.run_tool(*args)

    def write_json(self, name, doc):
        path = os.path.join(self.d, name)
        with open(path, "wb") as fh:
            fh.write(su.canonical(doc) + b"\n")
        return path

    def write_bcb(self, name, b):
        path = os.path.join(self.d, name)
        with open(path, "wb") as fh:
            fh.write(su.bcb_pack(b))
        return path

    def read_file(self, path):
        with open(path, "rb") as fh:
            return fh.read()

    def read_file_bcb(self, path):
        return su.bcb_unpack(self.read_file(path))

    def refix_crc(self, raw):
        raw = bytearray(raw)
        raw[-4:] = struct.pack("<I", zlib.crc32(bytes(raw[:-4])) & 0xFFFFFFFF)
        return bytes(raw)

    def test_valid_ab_slot_manifests_pack_and_verify_json(self):
        ma, p = self.pack("slotA.json", slot="A", rbi=1, commit="1" * 40)
        self.assertEqual(p.returncode, 0, p.stderr)
        ra = json.loads(p.stdout)
        mb, p = self.pack("slotB.json", slot="B", rbi=2)
        self.assertEqual(p.returncode, 0, p.stderr)
        rb = json.loads(p.stdout)
        for path, res, slot, rbi, commit in (
                (ma, ra, "A", 1, "1" * 40), (mb, rb, "B", 2, "2" * 40)):
            with open(path, "rb") as fh:
                raw = fh.read()
            doc = json.loads(raw.decode("ascii"))
            self.assertEqual(doc["schema"], su.SCHEMA)
            self.assertEqual(doc["target"], {"device": "drive4", "slot": slot})
            self.assertEqual(doc["release"]["rollback_index"], rbi)
            self.assertEqual(res["schema"], su.RESULT_SCHEMA)
            self.assertEqual(res["command"], "pack")
            self.assertIs(res["ok"], True)
            self.assertEqual(res["manifest_schema"], su.SCHEMA)
            self.assertEqual(res["out"], path)
            self.assertEqual(res["manifest_sha256"],
                             hashlib.sha256(raw).hexdigest())
            self.assertEqual(res["slot"], slot)
            self.assertEqual(res["rollback_index"], rbi)
            self.assertEqual(res["commit"], commit)
            self.assertEqual(res["image_sha256"], self.whole)
            self.assertEqual(res["key_id"], su.key_id(self.rel_pub))
            self.assertEqual(res["source_date_epoch"], 1766100000)
            self.assertIsNone(res["version"])

        # Deterministic repack with --json yields identical manifest bytes.
        ma2, p2 = self.pack("slotA-again.json", slot="A", rbi=1, commit="1" * 40)
        self.assertEqual(p2.returncode, 0, p2.stderr)
        self.assertEqual(self.read_file(ma), self.read_file(ma2))

        # Verify --json for both slots; bcb_view is null without --bcb.
        v = self.verify(mb, slot="B", pub=self.rel_pub)
        self.assertEqual(v.returncode, 0, v.stderr)
        rv = json.loads(v.stdout)
        self.assertEqual(rv["schema"], su.RESULT_SCHEMA)
        self.assertEqual(rv["command"], "verify")
        self.assertIs(rv["ok"], True)
        self.assertEqual(rv["manifest_schema"], su.SCHEMA)
        self.assertEqual(rv["slot"], "B")
        self.assertEqual(rv["rollback_index"], 2)
        self.assertEqual(rv["sha256"], self.whole)
        self.assertEqual(rv["key_id"], su.key_id(self.rel_pub))
        self.assertIsNone(rv["bcb_view"])
        va = self.verify(ma, slot="A", pub=self.rel_pub)
        self.assertEqual(va.returncode, 0, va.stderr)
        self.assertEqual(json.loads(va.stdout)["slot"], "A")
        self.assertEqual(json.loads(va.stdout)["rollback_index"], 1)

        # Default text output is unchanged when --json is absent.
        t = self.verify(mb, slot="B", pub=self.rel_pub, json_out=False)
        self.assertEqual(t.returncode, 0, t.stderr)
        self.assertTrue(t.stdout.startswith("OK slot=B rollback_index=2 sha256=%s"
                                            % self.whole))
        t2 = self.run_tool("pack", "--image", self.img, "--slot", "B",
                           "--commit", "2" * 40, "--source-date-epoch",
                           "1766100000", "--rollback-index", "2",
                           "--signing-key", self.rel, "--version", "2.0-vector",
                           "--out", os.path.join(self.d, "text.json"))
        self.assertEqual(t2.returncode, 0, t2.stderr)
        self.assertEqual(t2.stdout, "")
        self.assertEqual(t.stdout, self.verify(mb, slot="B", pub=self.rel_pub,
                                               json_out=False).stdout)

        # --json on pack without --out is a usage error (exit 2).
        bad = self.run_tool("pack", "--image", self.img, "--slot", "B",
                            "--commit", "2" * 40, "--source-date-epoch", "1",
                            "--rollback-index", "2", "--signing-key", self.rel,
                            "--json")
        self.assertEqual(bad.returncode, 2)
        self.assertEqual(bad.stdout, "")
        self.assertIn("--out", bad.stderr)

    def test_tampered_payload_and_signature_rejected(self):
        mb, p = self.pack("slotB.json", slot="B", rbi=2)
        self.assertEqual(p.returncode, 0, p.stderr)
        doc = json.loads(self.read_file(mb).decode("ascii"))

        # Flipped payload byte (whole-image/chunk digest failure).
        flip = os.path.join(self.d, "flip.hdv")
        with open(self.img, "rb") as src, open(flip, "wb") as dst:
            dst.write(src.read())
        with open(flip, "r+b") as fh:
            fh.seek(12345)
            b = fh.read(1)[0]
            fh.seek(12345)
            fh.write(bytes([b ^ 0xFF]))
        v = self.run_tool("verify", "--manifest", mb, "--image", flip,
                          "--slot", "B", "--pubkey", self.rel_pub, "--json")
        self.assertEqual(v.returncode, 1)
        self.assertEqual(v.stdout, "")
        self.assertIn("sha256", v.stderr.lower())
        # --json refusal contract: {"error","error_type"} on stderr, exit 1.
        err = json.loads(v.stderr)
        self.assertEqual(set(err), {"error", "error_type"})
        self.assertIn("sha256", err["error"].lower())
        self.assertTrue(err["error_type"])
        # Missing input under --json: same contract, OSError type named.
        miss = self.run_tool("verify", "--manifest",
                             os.path.join(self.d, "nope.json"),
                             "--image", self.img, "--slot", "B",
                             "--pubkey", self.rel_pub, "--json")
        self.assertEqual(miss.returncode, 1)
        self.assertEqual(miss.stdout, "")
        merr = json.loads(miss.stderr)
        self.assertEqual(merr["error_type"], "FileNotFoundError")
        # Without --json the historical FAIL: text form is unchanged.
        plain = self.run_tool("verify", "--manifest",
                              os.path.join(self.d, "nope.json"),
                              "--image", self.img, "--slot", "B",
                              "--pubkey", self.rel_pub)
        self.assertEqual(plain.returncode, 1)
        self.assertTrue(plain.stderr.startswith("FAIL: "))

        # Edited signed body (rollback_index) breaks the signature.
        tampered = copy.deepcopy(doc)
        tampered["release"]["rollback_index"] = 99
        tpath = self.write_json("tampered.json", tampered)
        v = self.verify(tpath, slot="B", pub=self.rel_pub)
        self.assertEqual(v.returncode, 1)
        self.assertEqual(v.stdout, "")
        self.assertIn("signature", v.stderr.lower())

        # Flipped signature byte breaks verification.
        sig = bytearray(base64.b64decode(doc["signature"]["value"]))
        sig[0] ^= 0x01
        badsig = copy.deepcopy(doc)
        badsig["signature"]["value"] = base64.b64encode(bytes(sig)).decode("ascii")
        bpath = self.write_json("badsig.json", badsig)
        v = self.verify(bpath, slot="B", pub=self.rel_pub)
        self.assertEqual(v.returncode, 1)
        self.assertEqual(v.stdout, "")
        self.assertIn("signature", v.stderr.lower())

        # Wrong trusted key / key_id mismatch.
        v = self.verify(mb, slot="B", pub=self.evil_pub)
        self.assertEqual(v.returncode, 1)
        self.assertIn("key_id", v.stderr)
        # Attacker-signed manifest refused under the release key.
        me, p = self.pack("evil.json", slot="B", rbi=9, key=self.evil)
        self.assertEqual(p.returncode, 0, p.stderr)
        v = self.verify(me, slot="B", pub=self.rel_pub)
        self.assertEqual(v.returncode, 1)
        self.assertIn("signature", v.stderr.lower())
        # Wrong slot for a valid signature.
        v = self.verify(mb, slot="A", pub=self.rel_pub)
        self.assertEqual(v.returncode, 1)
        self.assertIn("wrong slot", v.stderr)

    def test_schema_type_errors_are_clean_cli_failures(self):
        mb, p = self.pack("strict-b.json", slot="B", rbi=2)
        self.assertEqual(p.returncode, 0, p.stderr)
        doc = json.loads(self.read_file(mb).decode("ascii"))
        cases = [
            ("sig-int", lambda d: d["signature"].__setitem__("value", 5),
             "signature.value"),
            ("kid-int", lambda d: d["signature"].__setitem__("key_id", 123),
             "signature.key_id"),
            ("size-float", lambda d: d["image"].__setitem__("size", float(su.IMAGE_SIZE)),
             "image.size"),
            ("version-empty", lambda d: d["release"].__setitem__("version", ""),
             "version"),
        ]
        for label, mutate, frag in cases:
            bad = copy.deepcopy(doc)
            mutate(bad)
            path = self.write_json(label + ".json", bad)
            with self.subTest(label=label):
                p = self.verify(path, slot="B", pub=self.rel_pub, json_out=True)
                self.assertEqual(p.returncode, 1, p.stderr)
                self.assertEqual(p.stdout, "")
                self.assertNotIn("Traceback", p.stderr)
                err = json.loads(p.stderr)
                self.assertEqual(set(err), {"error", "error_type"})
                self.assertEqual(err["error_type"], "Fail")
                self.assertIn(frag, err["error"])
                plain = self.verify(path, slot="B", pub=self.rel_pub, json_out=False)
                self.assertEqual(plain.returncode, 1)
                self.assertTrue(plain.stderr.startswith("FAIL: "))
                self.assertIn(frag, plain.stderr)
                self.assertNotIn("Traceback", plain.stderr)
        raw = su.canonical(doc).decode("ascii")
        for label, text, frag in (
                ("dup", raw.replace('"product":"wozix"',
                                    '"product":"wozix","product":"wozix"', 1),
                 "duplicate JSON key"),
                ("nan", raw.replace('"source_date_epoch":1766100000',
                                    '"source_date_epoch":NaN', 1),
                 "non-finite JSON constant")):
            path = os.path.join(self.d, label + ".json")
            with open(path, "w", encoding="ascii") as fh:
                fh.write(text)
            with self.subTest(label=label):
                p = self.verify(path, slot="B", pub=self.rel_pub, json_out=True)
                self.assertEqual(p.returncode, 1, p.stderr)
                self.assertEqual(p.stdout, "")
                self.assertNotIn("Traceback", p.stderr)
                err = json.loads(p.stderr)
                self.assertEqual(err["error_type"], "Fail")
                self.assertIn(frag, err["error"])
        out = os.path.join(self.d, "empty-version.json")
        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "2" * 40, "--source-date-epoch", "1766100000",
                          "--rollback-index", "2", "--signing-key", self.rel,
                          "--version", "", "--out", out, "--json")
        self.assertEqual(p.returncode, 1, p.stderr)
        self.assertEqual(p.stdout, "")
        self.assertNotIn("Traceback", p.stderr)
        self.assertIn("version", json.loads(p.stderr)["error"])
        self.assertFalse(os.path.exists(out))
        for label, args, frag in (
                ("empty-key", ["--signing-key", ""], "--signing-key"),
                ("empty-keyring", ["--signing-key", self.rel, "--keyring", ""],
                 "--keyring")):
            p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                              "--commit", "2" * 40, "--source-date-epoch", "1766100000",
                              "--rollback-index", "2", "--out",
                              os.path.join(self.d, label + ".json"), "--json", *args)
            self.assertEqual(p.returncode, 1, p.stderr)
            self.assertEqual(p.stdout, "")
            self.assertNotIn("Traceback", p.stderr)
            self.assertIn(frag, json.loads(p.stderr)["error"])
        p = self.run_tool("verify", "--manifest", mb, "--image", self.img,
                          "--slot", "B", "--keyring", "", "--json")
        self.assertEqual(p.returncode, 1, p.stderr)
        self.assertEqual(p.stdout, "")
        self.assertNotIn("Traceback", p.stderr)
        err = json.loads(p.stderr)
        self.assertEqual(err["error_type"], "Fail")
        self.assertIn("--keyring", err["error"])

    def test_downgrade_rollback_guard_and_bcb_metadata(self):
        bcb_path = os.path.join(self.d, "bcb.bin")
        p = self.run_tool("bcb-init", "--out", bcb_path, "--active", "A", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["schema"], r["command"], r["ok"]),
                         (su.RESULT_SCHEMA, "bcb-init", True))
        self.assertEqual(r["bcb_view"]["active"], "A")
        self.assertEqual(r["bcb_view"]["min_rollback"], 0)
        self.assertEqual(r["bcb_view"]["slots"]["A"]["state"], "good")
        self.assertEqual(r["bcb_view"]["slots"]["B"]["state"], "empty")

        ma1, p = self.pack("slotA-rbi1.json", slot="A", rbi=1, commit="1" * 40)
        self.assertEqual(p.returncode, 0, p.stderr)
        mb3, p = self.pack("slotB-rbi3.json", slot="B", rbi=3)
        self.assertEqual(p.returncode, 0, p.stderr)
        # Active-slot refusal is checked before rollback; A is active initially.
        v = self.verify(ma1, slot="A", pub=self.rel_pub, bcb=bcb_path)
        self.assertEqual(v.returncode, 1)
        self.assertIn("active slot", v.stderr)

        # Stage B (rbi 3) with JSON, boot once, then commit.
        p = self.run_tool("bcb-stage", "--bcb", bcb_path, "--manifest", mb3,
                          "--image", self.img, "--slot", "B",
                          "--pubkey", self.rel_pub, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["slot"], r["rollback_index"],
                          r["pending_tries"], r["sha256"]),
                         ("bcb-stage", "B", 3, 3, self.whole))
        self.assertEqual(r["bcb_view"]["slots"]["B"]["state"], "pending")
        self.assertEqual(r["bcb_view"]["slots"]["B"]["tries"], 3)

        p = self.run_tool("bcb-boot", "--bcb", bcb_path, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["slot"]), ("bcb-boot", "B"))
        self.assertEqual(r["bcb_view"]["slots"]["B"]["tries"], 2)
        self.assertEqual(r["bcb_view"]["booted"], "B")

        p = self.run_tool("bcb-commit", "--bcb", bcb_path, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["slot"], r["min_rollback"]),
                         ("bcb-commit", "B", 3))
        self.assertEqual(r["bcb_view"]["active"], "B")
        self.assertEqual(r["bcb_view"]["min_rollback"], 3)

        # Downgrade guard: older signed rbi 2 verifies alone, refuses with BCB.
        ma2, p = self.pack("slotA-rbi2.json", slot="A", rbi=2, commit="1" * 40)
        self.assertEqual(p.returncode, 0, p.stderr)
        v = self.verify(ma2, slot="A", pub=self.rel_pub)
        self.assertEqual(v.returncode, 0, v.stderr)
        v = self.verify(ma2, slot="A", pub=self.rel_pub, bcb=bcb_path)
        self.assertEqual(v.returncode, 1)
        self.assertEqual(v.stdout, "")
        self.assertIn("rollback refused", v.stderr)
        self.assertIn("2 < device minimum 3", v.stderr)
        p = self.run_tool("bcb-stage", "--bcb", bcb_path, "--manifest", ma2,
                          "--image", self.img, "--slot", "A",
                          "--pubkey", self.rel_pub, "--json")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        self.assertIn("rollback refused", p.stderr)

        # Equal rbi is allowed; vm JSON includes the BCB metadata view.
        ma3, p = self.pack("slotA-rbi3.json", slot="A", rbi=3, commit="1" * 40)
        self.assertEqual(p.returncode, 0, p.stderr)
        v = self.verify(ma3, slot="A", pub=self.rel_pub, bcb=bcb_path)
        self.assertEqual(v.returncode, 0, v.stderr)
        rv = json.loads(v.stdout)
        self.assertEqual(rv["bcb_view"]["active"], "B")
        self.assertEqual(rv["bcb_view"]["min_rollback"], 3)
        self.assertEqual(rv["rollback_index"], 3)

        # bcb-validate accepts the committed BCB and rejects inconsistent metadata.
        p = self.run_tool("bcb-validate", "--bcb", bcb_path, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["ok"]), ("bcb-validate", True))
        self.assertEqual(r["bcb_view"]["min_rollback"], 3)
        p = self.run_tool("bcb-validate", "--bcb", bcb_path)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertTrue(p.stdout.startswith("OK bcb active=B"))

        committed = self.read_file_bcb(bcb_path)
        # min_rollback mismatch with active slot rollback_index.
        bad = copy.deepcopy(committed)
        bad["min_rollback"] = 1
        bp = self.write_bcb("bad-min.bin", bad)
        p = self.run_tool("bcb-validate", "--bcb", bp, "--json")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        self.assertIn("min_rollback", p.stderr)
        v = self.verify(ma3, slot="A", pub=self.rel_pub, bcb=bp)
        self.assertEqual(v.returncode, 1)
        self.assertIn("min_rollback", v.stderr)
        # Active slot is not good.
        b = bcb(active=0, slota=slot(su.ST_EMPTY))
        bp = self.write_bcb("bad-active.bin", b)
        p = self.run_tool("bcb-validate", "--bcb", bp)
        self.assertEqual(p.returncode, 1)
        self.assertIn("active slot A is empty", p.stderr)
        # Non-pending slot has nonzero tries.
        b = bcb(active=0, slota=slot(su.ST_GOOD, rbi=2),
                slotb=slot(su.ST_GOOD, tries=1, rbi=2), minrb=2)
        bp = self.write_bcb("bad-tries.bin", b)
        p = self.run_tool("bcb-validate", "--bcb", bp)
        self.assertEqual(p.returncode, 1)
        self.assertIn("tries=1, expected 0", p.stderr)
        # Pending slot below min_rollback.
        b = bcb(active=0, slota=slot(su.ST_GOOD, rbi=2),
                slotb=slot(su.ST_PENDING, tries=3, rbi=1), minrb=2)
        bp = self.write_bcb("bad-pending-rbi.bin", b)
        p = self.run_tool("bcb-validate", "--bcb", bp)
        self.assertEqual(p.returncode, 1)
        self.assertIn("pending slot B rollback_index 1 < min_rollback 2", p.stderr)
        # Booted slot marked bad.
        b = bcb(active=0, slota=slot(su.ST_GOOD, rbi=0),
                slotb=slot(su.ST_BAD, rbi=2), minrb=0, booted=1)
        bp = self.write_bcb("bad-booted.bin", b)
        p = self.run_tool("bcb-validate", "--bcb", bp)
        self.assertEqual(p.returncode, 1)
        self.assertIn("booted slot B is bad", p.stderr)

        # Staged/boot/rollback/commit snapshots all satisfy metadata rules.
        snapshot_probe = os.path.join(self.d, "probe.bin")
        p = self.run_tool("bcb-init", "--out", snapshot_probe, "--active", "A")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(self.run_tool("bcb-stage", "--bcb", snapshot_probe,
                                       "--manifest", mb3, "--image", self.img,
                                       "--slot", "B", "--pubkey",
                                       self.rel_pub).returncode, 0)
        for _ in range(3):
            self.assertEqual(su.validate_bcb_metadata(
                su.bcb_read(snapshot_probe)), None)
            self.assertEqual(self.run_tool("bcb-boot", "--bcb",
                                           snapshot_probe).returncode, 0)
        self.assertEqual(su.validate_bcb_metadata(
            su.bcb_read(snapshot_probe)), None)
        p = self.run_tool("bcb-boot", "--bcb", snapshot_probe, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual(r["slot"], "A")
        self.assertEqual(r["bcb_view"]["slots"]["B"]["state"], "bad")

        # Reserved pad/reserved bytes are rejected even with a valid CRC.
        raw = su.bcb_pack(self.read_file_bcb(bcb_path))
        for off, frag in ((7, "header reserved pad"),
                          (su.HDR.size + 2, "slot A reserved pad"), (100, "reserved bytes")):
            mut = bytearray(raw)
            mut[off] = 1
            with self.assertRaises(su.Fail) as cm:
                su.bcb_unpack(self.refix_crc(mut))
            self.assertIn(frag, str(cm.exception))
            cpath = os.path.join(self.d, "corrupt-%d.bin" % off)
            with open(cpath, "wb") as fh:
                fh.write(self.refix_crc(mut))
            p = self.run_tool("bcb-validate", "--bcb", cpath)
            self.assertEqual(p.returncode, 1)
            self.assertIn(frag, p.stderr)

    def test_committed_vector_bcb_snapshots_validate(self):
        vec_path = os.path.join(HERE, "..", "tests", "vectors", "wozix-ota",
                                "vectors.json")
        with open(vec_path, "r", encoding="ascii") as fh:
            vec = json.load(fh)
        self.assertEqual(set(vec["bcb_snapshots"]),
                         {"initA", "stagedB", "boot1B", "boot2B", "boot3B",
                          "rollbackA", "commitB"})
        for name, hexsnap in vec["bcb_snapshots"].items():
            b = su.bcb_unpack(bytes.fromhex(hexsnap))
            su.validate_bcb_metadata(b)
            path = os.path.join(self.d, name + ".bin")
            with open(path, "wb") as fh:
                fh.write(bytes.fromhex(hexsnap))
            p = self.run_tool("bcb-validate", "--bcb", path, "--json")
            self.assertEqual(p.returncode, 0, (name, p.stderr))
            self.assertEqual(json.loads(p.stdout)["command"], "bcb-validate")

    def test_json_surface_keygen_keyring_and_bcb_commands(self):
        # keygen --json
        key = os.path.join(self.d, "k.pem")
        pub = os.path.join(self.d, "k.pub")
        p = self.run_tool("keygen", "--out-key", key, "--out-pub", pub, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["schema"], r["command"], r["ok"]),
                         (su.RESULT_SCHEMA, "keygen", True))
        self.assertEqual(r["key_id"], su.key_id(pub))
        self.assertEqual((r["out_key"], r["out_pub"]), (key, pub))

        # keyring-init/add/rotate/revoke --json + show --json.
        kr = os.path.join(self.d, "kr.json")
        p = self.run_tool("keyring-init", "--pubkey", self.rel_pub,
                          "--out", kr, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["key_id"], r["status"]),
                         ("keyring-init", su.key_id(self.rel_pub), "active"))
        p = self.run_tool("keyring-add", "--keyring", kr, "--pubkey", pub,
                          "--status", "retired", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["status"], r["key_id"]),
                         ("keyring-add", "retired", su.key_id(pub)))
        p = self.run_tool("keyring-rotate", "--keyring", kr,
                          "--pubkey", self.evil_pub, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual(r["command"], "keyring-rotate")
        self.assertEqual(r["active_key_id"], su.key_id(self.evil_pub))
        self.assertEqual(r["retired"], 1)
        p = self.run_tool("keyring-revoke", "--keyring", kr, "--key-id",
                          su.key_id(pub), "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["status"]),
                         ("keyring-revoke", "revoked"))
        p = self.run_tool("keyring-show", "--keyring", kr, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        view = json.loads(p.stdout)
        self.assertEqual(view["schema"], su.KEYRING_SCHEMA)
        self.assertEqual({k["key_id"]: k["status"] for k in view["keys"]},
                         {su.key_id(self.rel_pub): "retired",
                          su.key_id(self.evil_pub): "active",
                          su.key_id(pub): "revoked"})

        # Pack with keyring via the active rotated key + --json.
        m, p = self.pack("rotated.json", slot="B", rbi=4, key=self.evil,
                         extra=["--keyring", kr])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(json.loads(p.stdout)["key_id"], su.key_id(self.evil_pub))

        # bcb-show --json stays a view; boot/commit JSON results are structured.
        bcbp = os.path.join(self.d, "b.bin")
        self.assertEqual(self.run_tool("bcb-init", "--out", bcbp,
                                       "--active", "A").returncode, 0)
        p = self.run_tool("bcb-show", "--bcb", bcbp, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(json.loads(p.stdout)["active"], "A")
        p = self.run_tool("bcb-stage", "--bcb", bcbp, "--manifest", m,
                          "--image", self.img, "--slot", "B",
                          "--keyring", kr, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(json.loads(p.stdout)["command"], "bcb-stage")
        for cmd in ("bcb-boot", "bcb-commit"):
            p = self.run_tool(cmd, "--bcb", bcbp, "--json")
            self.assertEqual(p.returncode, 0, p.stderr)
            r = json.loads(p.stdout)
            self.assertEqual((r["schema"], r["command"], r["ok"]),
                             (su.RESULT_SCHEMA, cmd, True))
            self.assertEqual(r["slot"], "B")

    def test_bcb_dry_run_previews_without_writing(self):
        # A2-2329: --dry-run validates and previews BCB mutations without I/O.
        bcbp = os.path.join(self.d, "dry.bin")
        p = self.run_tool("bcb-init", "--out", bcbp, "--active", "A",
                          "--dry-run", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["schema"], r["command"], r["ok"]),
                         (su.RESULT_SCHEMA, "bcb-init", True))
        self.assertIs(r["dry_run"], True)
        self.assertIs(r["bcb_written"], False)
        self.assertEqual(r["bcb_view"]["active"], "A")
        self.assertEqual(r["bcb_view"]["slots"]["B"]["state"], "empty")
        self.assertFalse(os.path.exists(bcbp))

        sentinel = os.path.join(self.d, "sentinel.bin")
        with open(sentinel, "wb") as fh:
            fh.write(b"keep-this-bcb")
        p = self.run_tool("bcb-init", "--out", sentinel, "--active", "B",
                          "--dry-run")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout.strip(),
                         "dry-run bcb-init active=B (bcb not written)")
        self.assertEqual(self.read_file(sentinel), b"keep-this-bcb")

        p = self.run_tool("bcb-init", "--out", bcbp, "--active", "A", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertNotIn("dry_run", r)
        self.assertNotIn("bcb_written", r)
        initial = self.read_file(bcbp)
        mb, p = self.pack("dry-b3.json", slot="B", rbi=3)
        self.assertEqual(p.returncode, 0, p.stderr)

        p = self.run_tool("bcb-stage", "--bcb", bcbp, "--manifest", mb,
                          "--image", self.img, "--slot", "B",
                          "--pubkey", self.rel_pub, "--dry-run")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout.strip(),
                         "dry-run staged slot=B pending tries=3 (bcb unchanged)")
        self.assertEqual(self.read_file(bcbp), initial)
        p = self.run_tool("bcb-stage", "--bcb", bcbp, "--manifest", mb,
                          "--image", self.img, "--slot", "B",
                          "--pubkey", self.rel_pub, "--dry-run", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["slot"], r["rollback_index"],
                          r["pending_tries"]), ("bcb-stage", "B", 3, 3))
        self.assertIs(r["dry_run"], True)
        self.assertIs(r["bcb_written"], False)
        self.assertEqual(r["sha256"], self.whole)
        self.assertEqual(r["bcb_view"]["slots"]["B"]["state"], "pending")
        self.assertEqual(r["bcb_view"]["slots"]["B"]["tries"], 3)
        self.assertEqual(self.read_file(bcbp), initial)

        p = self.run_tool("bcb-stage", "--bcb", bcbp, "--manifest", mb,
                          "--image", self.img, "--slot", "B",
                          "--pubkey", self.rel_pub, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        rr = json.loads(p.stdout)
        self.assertNotIn("dry_run", rr)
        self.assertNotIn("bcb_written", rr)
        self.assertEqual(rr["bcb_view"], r["bcb_view"])
        staged = self.read_file(bcbp)
        self.assertNotEqual(staged, initial)

        p = self.run_tool("bcb-boot", "--bcb", bcbp, "--dry-run")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout.strip(), "dry-run boot slot=B (bcb unchanged)")
        self.assertEqual(self.read_file(bcbp), staged)
        p = self.run_tool("bcb-boot", "--bcb", bcbp, "--dry-run", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["slot"]), ("bcb-boot", "B"))
        self.assertIs(r["dry_run"], True)
        self.assertIs(r["bcb_written"], False)
        self.assertEqual(r["bcb_view"]["booted"], "B")
        self.assertEqual(r["bcb_view"]["slots"]["B"]["tries"], 2)
        p = self.run_tool("bcb-boot", "--bcb", bcbp, "--dry-run", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(json.loads(p.stdout), r)
        self.assertEqual(self.read_file(bcbp), staged)
        p = self.run_tool("bcb-boot", "--bcb", bcbp, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        rr = json.loads(p.stdout)
        self.assertEqual(rr["bcb_view"], r["bcb_view"])
        self.assertNotIn("dry_run", rr)
        booted = self.read_file(bcbp)
        self.assertNotEqual(booted, staged)

        p = self.run_tool("bcb-commit", "--bcb", bcbp, "--dry-run")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout.strip(),
                         "dry-run committed slot=B min_rollback=3 (bcb unchanged)")
        self.assertEqual(self.read_file(bcbp), booted)
        p = self.run_tool("bcb-commit", "--bcb", bcbp, "--dry-run", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        r = json.loads(p.stdout)
        self.assertEqual((r["command"], r["slot"], r["min_rollback"]),
                         ("bcb-commit", "B", 3))
        self.assertIs(r["dry_run"], True)
        self.assertIs(r["bcb_written"], False)
        self.assertEqual(r["bcb_view"]["active"], "B")
        self.assertEqual(r["bcb_view"]["slots"]["B"]["state"], "good")
        self.assertEqual(r["bcb_view"]["slots"]["B"]["tries"], 0)
        self.assertEqual(self.read_file(bcbp), booted)
        p = self.run_tool("bcb-commit", "--bcb", bcbp, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        rr = json.loads(p.stdout)
        self.assertEqual(rr["bcb_view"], r["bcb_view"])
        self.assertNotIn("dry_run", rr)
        self.assertNotEqual(self.read_file(bcbp), booted)

    def test_bcb_dry_run_refusals_and_cli_guards(self):
        bcbp = os.path.join(self.d, "dry-refuse.bin")
        p = self.run_tool("bcb-init", "--out", bcbp, "--active", "A", "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        initial = self.read_file(bcbp)

        p = self.run_tool("bcb-commit", "--bcb", bcbp, "--dry-run", "--json")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        err = json.loads(p.stderr)
        self.assertEqual(set(err), {"error", "error_type"})
        self.assertIn("nothing booted", err["error"])
        self.assertEqual(self.read_file(bcbp), initial)
        p = self.run_tool("bcb-commit", "--bcb", bcbp, "--dry-run")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        self.assertTrue(p.stderr.startswith("FAIL: "))
        self.assertIn("nothing booted", p.stderr)
        self.assertEqual(self.read_file(bcbp), initial)

        ma1, p = self.pack("dry-a1.json", slot="A", rbi=1)
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.run_tool("bcb-stage", "--bcb", bcbp, "--manifest", ma1,
                          "--image", self.img, "--slot", "A",
                          "--pubkey", self.rel_pub, "--dry-run", "--json")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        err = json.loads(p.stderr)
        self.assertEqual(set(err), {"error", "error_type"})
        self.assertIn("active slot", err["error"])
        self.assertEqual(self.read_file(bcbp), initial)

        mb3, p = self.pack("dry-b3.json", slot="B", rbi=3)
        self.assertEqual(p.returncode, 0, p.stderr)
        doc = json.loads(self.read_file(mb3).decode("ascii"))
        doc["release"]["rollback_index"] = 99
        tampered = self.write_json("dry-tampered.json", doc)
        p = self.run_tool("bcb-stage", "--bcb", bcbp, "--manifest", tampered,
                          "--image", self.img, "--slot", "B",
                          "--pubkey", self.rel_pub, "--dry-run", "--json")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        err = json.loads(p.stderr)
        self.assertIn("signature", err["error"].lower())
        self.assertEqual(self.read_file(bcbp), initial)

        flip = os.path.join(self.d, "dry-flip.hdv")
        shutil.copyfile(self.img, flip)
        with open(flip, "r+b") as fh:
            fh.seek(12345)
            byte = fh.read(1)
            fh.seek(12345)
            fh.write(bytes([byte[0] ^ 0xFF]))
        p = self.run_tool("bcb-stage", "--bcb", bcbp, "--manifest", mb3,
                          "--image", flip, "--slot", "B",
                          "--pubkey", self.rel_pub, "--dry-run", "--json")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        err = json.loads(p.stderr)
        self.assertIn("sha256", err["error"].lower())
        self.assertEqual(self.read_file(bcbp), initial)

        for args in (["bcb-stage", "--bcb", bcbp, "--manifest", mb3,
                      "--image", self.img, "--slot", "B",
                      "--pubkey", self.rel_pub],
                     ["bcb-boot", "--bcb", bcbp],
                     ["bcb-commit", "--bcb", bcbp]):
            p = self.run_tool(*args)
            self.assertEqual(p.returncode, 0, p.stderr)
        committed = self.read_file(bcbp)
        ma2, p = self.pack("dry-a2.json", slot="A", rbi=2)
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.run_tool("bcb-stage", "--bcb", bcbp, "--manifest", ma2,
                          "--image", self.img, "--slot", "A",
                          "--pubkey", self.rel_pub, "--dry-run", "--json")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        err = json.loads(p.stderr)
        self.assertIn("rollback refused", err["error"])
        self.assertEqual(self.read_file(bcbp), committed)

        for cmd, extra in (("bcb-show", ["--bcb", bcbp]),
                           ("bcb-validate", ["--bcb", bcbp]),
                           ("verify", ["--manifest", mb3, "--image", self.img,
                                       "--slot", "B", "--pubkey", self.rel_pub])):
            p = self.run_tool(cmd, *extra, "--dry-run")
            self.assertEqual(p.returncode, 2, (cmd, p.stdout, p.stderr))
            self.assertEqual(p.stdout, "")
            self.assertIn("unrecognized arguments", p.stderr)
        self.assertEqual(self.read_file(bcbp), committed)

        nope = os.path.join(self.d, "dry-bad-init.bin")
        p = self.run_tool("bcb-init", "--out", nope, "--active", "C",
                          "--dry-run", "--json")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        self.assertEqual(json.loads(p.stderr)["error_type"], "Fail")
        self.assertFalse(os.path.exists(nope))

    def test_atomic_writes_and_output_collision_guards(self):
        d = self.d
        img_copy = os.path.join(d, "imgcopy.hdv")
        shutil.copyfile(self.img, img_copy)
        img_before = self.read_file(img_copy)
        p = self.run_tool("pack", "--image", img_copy, "--slot", "B",
                          "--commit", "2" * 40, "--source-date-epoch",
                          "1766100000", "--rollback-index", "2",
                          "--signing-key", self.rel, "--out", img_copy,
                          "--json")
        self.assertEqual(p.returncode, 1)
        self.assertNotIn("Traceback", p.stderr)
        err = json.loads(p.stderr)
        self.assertEqual(err["error_type"], "Fail")
        self.assertIn("refusing to overwrite input image", err["error"])
        self.assertEqual(self.read_file(img_copy), img_before)

        key_copy = os.path.join(d, "keycopy.pem")
        shutil.copyfile(self.rel, key_copy)
        key_before = self.read_file(key_copy)
        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "2" * 40, "--source-date-epoch",
                          "1766100000", "--rollback-index", "2",
                          "--signing-key", key_copy, "--out", key_copy,
                          "--json")
        self.assertEqual(p.returncode, 1)
        self.assertIn("refusing to overwrite input signing key",
                      json.loads(p.stderr)["error"])
        self.assertEqual(self.read_file(key_copy), key_before)

        kr = os.path.join(d, "collision-kr.json")
        p = self.run_tool("keyring-init", "--pubkey", self.rel_pub,
                          "--out", kr)
        self.assertEqual(p.returncode, 0, p.stderr)
        kr_copy = os.path.join(d, "krcopy.json")
        shutil.copyfile(kr, kr_copy)
        kr_before = self.read_file(kr_copy)
        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "2" * 40, "--source-date-epoch",
                          "1766100000", "--rollback-index", "2",
                          "--signing-key", self.rel, "--keyring", kr_copy,
                          "--out", kr_copy, "--json")
        self.assertEqual(p.returncode, 1)
        self.assertIn("refusing to overwrite input keyring",
                      json.loads(p.stderr)["error"])
        self.assertEqual(self.read_file(kr_copy), kr_before)

        same_key = os.path.join(d, "same-key.pem")
        p = self.run_tool("keygen", "--out-key", same_key,
                          "--out-pub", same_key)
        self.assertEqual(p.returncode, 1)
        self.assertNotIn("Traceback", p.stderr)
        self.assertFalse(os.path.exists(same_key))

        pub_copy = os.path.join(d, "pubcopy.pub")
        shutil.copyfile(self.rel_pub, pub_copy)
        pub_before = self.read_file(pub_copy)
        p = self.run_tool("keyring-init", "--pubkey", pub_copy,
                          "--out", pub_copy)
        self.assertEqual(p.returncode, 1)
        self.assertIn("refusing to overwrite input public key", p.stderr)
        self.assertEqual(self.read_file(pub_copy), pub_before)

        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "2" * 40, "--source-date-epoch",
                          "1766100000", "--rollback-index", "2",
                          "--signing-key", self.rel, "--out", "")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        self.assertIn("--out", p.stderr)

        victim = os.path.join(d, "victim.txt")
        with open(victim, "wb") as fh:
            fh.write(b"safe")
        bcb_target = os.path.join(d, "atomic.bin")
        os.symlink(victim, bcb_target + ".new")
        p = self.run_tool("bcb-init", "--out", bcb_target, "--active", "A")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(self.read_file(victim), b"safe")
        self.assertTrue(os.path.islink(bcb_target + ".new"))
        self.assertFalse(os.path.islink(bcb_target))
        self.assertEqual(self.read_file_bcb(bcb_target)["active"], 0)

        kr_target = os.path.join(d, "atomic.json")
        os.symlink(victim, kr_target + ".new")
        p = self.run_tool("keyring-init", "--pubkey", self.rel_pub,
                          "--out", kr_target)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(self.read_file(victim), b"safe")
        self.assertTrue(os.path.islink(kr_target + ".new"))
        self.assertFalse(os.path.islink(kr_target))
        self.assertEqual(su.load_keyring(kr_target)["keys"][0]["status"],
                         "active")

        victim2 = os.path.join(d, "victim2.txt")
        with open(victim2, "wb") as fh:
            fh.write(b"safe2")
        out_link = os.path.join(d, "outlink.json")
        os.symlink(victim2, out_link)
        p = self.run_tool("pack", "--image", self.img, "--slot", "B",
                          "--commit", "2" * 40, "--source-date-epoch",
                          "1766100000", "--rollback-index", "2",
                          "--signing-key", self.rel, "--out", out_link,
                          "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(self.read_file(victim2), b"safe2")
        self.assertFalse(os.path.islink(out_link))
        self.assertEqual(su.load_manifest(out_link)["target"]["slot"], "B")

        victim_key = os.path.join(d, "victim-key.txt")
        with open(victim_key, "wb") as fh:
            fh.write(b"safe-key")
        key_link = os.path.join(d, "keylink.pem")
        os.symlink(victim_key, key_link)
        pub_out = os.path.join(d, "newpub.pub")
        p = self.run_tool("keygen", "--out-key", key_link, "--out-pub",
                          pub_out, "--json")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(self.read_file(victim_key), b"safe-key")
        self.assertFalse(os.path.islink(key_link))
        self.assertEqual(os.stat(key_link).st_mode & 0o777, 0o600)
        self.assertEqual(os.stat(pub_out).st_mode & 0o777, 0o644)
        self.assertEqual(json.loads(p.stdout)["key_id"], su.key_id(pub_out))
        self.assertEqual([n for n in os.listdir(d) if n.endswith(".tmp")], [])


if __name__ == "__main__":
    unittest.main()
