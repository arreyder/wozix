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
    with open(path, "w") as fh:
        fh.write("-----BEGIN PRIVATE KEY-----\n"
                 + base64.b64encode(der).decode() + "\n-----END PRIVATE KEY-----\n")
    pub = path[:-4] + ".pub"
    subprocess.run(["openssl", "pkey", "-in", path, "-pubout", "-out", pub],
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
        dev = bcb(active=0, slota=slot(su.ST_GOOD, rbi=2), minrb=3)
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, img, "B", self.rel_pub, dev)
        self.assertIn("rollback refused", str(cm.exception))
        dev2 = bcb(active=1, slotb=slot(su.ST_GOOD, rbi=2), minrb=0)
        with self.assertRaises(su.Fail) as cm:
            su.verify_manifest(m, img, "B", self.rel_pub, dev2)
        self.assertIn("active slot", str(cm.exception))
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

    def test_bad_json_file(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "k.json")
            with open(p, "wb") as fh:
                fh.write(b"not json")
            with self.assertRaises(su.Fail) as cm:
                su.load_keyring(p)
            self.assertIn("not valid JSON", str(cm.exception))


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


if __name__ == "__main__":
    unittest.main()
