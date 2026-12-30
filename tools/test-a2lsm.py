#!/usr/bin/env python3
"""Tests for the HOST-only a2lsm LSM-tree KV reference (A2-2177).

Run: python3 -I -B tools/test-a2lsm.py
"""
import ast
import importlib.util
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

sys.dont_write_bytecode = True

HERE = os.path.dirname(os.path.abspath(__file__))
MODULE_PATH = os.path.join(HERE, "a2lsm.py")
_spec = importlib.util.spec_from_file_location("a2lsm", MODULE_PATH)
lsm = importlib.util.module_from_spec(_spec)
sys.modules[_spec.name] = lsm
_spec.loader.exec_module(lsm)


def entries(pairs):
    return tuple(lsm.Entry(k, v) for k, v in pairs)


class WalCodecTests(unittest.TestCase):
    def test_wal_exact_layout_and_roundtrip(self):
        put = lsm.WalRecord(1, b"k", b"v")
        frame = lsm.encode_wal_record(put)
        self.assertEqual(frame[:8], bytes.fromhex("0100000001010100"))
        self.assertEqual(frame[8:10], b"kv")
        self.assertEqual(len(frame), 8 + 2 + 4)
        self.assertEqual(struct.unpack("<I", frame[-4:])[0],
                         zlib.crc32(frame[:-4]) & 0xFFFFFFFF)
        records, used = lsm.decode_wal_records(frame)
        self.assertEqual(records, (put,))
        self.assertEqual(used, len(frame))

        # Delete and empty-value put have distinct ops/values.
        delete = lsm.WalRecord(2, b"k", None)
        empty = lsm.WalRecord(3, b"e", b"")
        del_frame = lsm.encode_wal_record(delete)
        empty_frame = lsm.encode_wal_record(empty)
        self.assertEqual(del_frame[:8], bytes.fromhex("0200000002010000"))
        self.assertEqual(empty_frame[:8], bytes.fromhex("0300000001010000"))
        self.assertEqual(len(del_frame), 8 + 1 + 4)
        stream = frame + del_frame + empty_frame
        records, used = lsm.decode_wal_records(stream)
        self.assertEqual(records, (put, delete, empty))
        self.assertEqual(used, len(stream))
        self.assertIsNone(records[1].value)
        self.assertEqual(records[2].value, b"")

        # Max key/value sizes are accepted; one over is rejected.
        max_rec = lsm.WalRecord(4, b"k" * 32, b"v" * 128)
        self.assertEqual(len(lsm.encode_wal_record(max_rec)), 12 + 32 + 128)
        for rec in (
            lsm.WalRecord(0, b"k", b"v"),
            lsm.WalRecord(1, b"", b"v"),
            lsm.WalRecord(1, b"k" * 33, b"v"),
            lsm.WalRecord(1, b"k", b"v" * 129),
            lsm.WalRecord(True, b"k", b"v"),
            lsm.WalRecord(1, b"k", "not-bytes"),
            lsm.WalRecord(1, "not-bytes", b"v"),
        ):
            with self.subTest(rec=rec):
                with self.assertRaises(lsm.LsmError):
                    lsm.encode_wal_record(rec)
        with self.assertRaises(lsm.LsmError):
            lsm.encode_wal_record(object())

    def test_wal_torn_tail_and_corruption(self):
        frames = [
            lsm.encode_wal_record(lsm.WalRecord(i + 1, bytes([97 + i]),
                                                bytes([49 + i])))
            for i in range(3)
        ]
        stream = b"".join(frames)
        ends = [len(frames[0]), len(frames[0]) + len(frames[1]), len(stream)]
        for cut in range(len(stream) + 1):
            with self.subTest(cut=cut):
                records, used = lsm.decode_wal_records(stream[:cut])
                expected = sum(1 for end in ends if end <= cut)
                self.assertEqual(len(records), expected)
                self.assertEqual(used, 0 if expected == 0 else ends[expected - 1])
        self.assertEqual(lsm.decode_wal_records(b"")[0], ())
        # Bad CRC and trailing garbage stop at the last valid frame.
        corrupt = bytearray(stream)
        corrupt[-1] ^= 0xFF
        records, used = lsm.decode_wal_records(bytes(corrupt))
        self.assertEqual(records, (lsm.WalRecord(1, b"a", b"1"),
                                   lsm.WalRecord(2, b"b", b"2")))
        self.assertEqual(used, ends[1])
        records, used = lsm.decode_wal_records(stream + b"garbage-tail")
        self.assertEqual(len(records), 3)
        self.assertEqual(used, len(stream))
        # Invalid header fields are treated as tail/truncation.
        self.assertEqual(lsm.decode_wal_records(b"\x01\x00\x00\x00\x03\x01\x00\x00"),
                         ((), 0))
        # Valid CRC with non-increasing sequence is corruption, not a tear.
        bad_seq = (lsm.encode_wal_record(lsm.WalRecord(2, b"a", b"1"))
                   + lsm.encode_wal_record(lsm.WalRecord(2, b"b", b"2")))
        with self.assertRaises(lsm.LsmError):
            lsm.decode_wal_records(bad_seq)
        with self.assertRaises(lsm.LsmError):
            lsm.decode_wal_records("text")


class SstableCodecTests(unittest.TestCase):
    def test_sstable_exact_layout_and_roundtrip(self):
        data = lsm.encode_sstable(entries([
            (b"a", b"1"), (b"b", None), (b"c", b""),
        ]))
        (magic, version, r1, block_size, count, blocks, bloom_bytes,
         r2) = lsm.SSTABLE_HEADER.unpack_from(data, 0)
        self.assertEqual(magic, b"A2SST1")
        self.assertEqual((version, r1, block_size, count, blocks, bloom_bytes, r2),
                         (1, 0, 1024, 3, 1, 32, 0))
        self.assertEqual(len(data), 24 + 1024 + 32)
        # First block begins with exact entry records and zero padding.
        at = 24
        self.assertEqual(data[at:at + 6], bytes([1, 1, 1, 0]) + b"a" + b"1")
        at += 6
        self.assertEqual(data[at:at + 5], bytes([2, 1, 0, 0]) + b"b")
        at += 5
        self.assertEqual(data[at:at + 5], bytes([1, 1, 0, 0]) + b"c")
        at += 5
        self.assertEqual(data[at:24 + 1024], b"\0" * (24 + 1024 - at))
        bloom = data[24 + 1024:]
        self.assertEqual(bloom, lsm.bloom_filter([b"a", b"b", b"c"]))
        for key in (b"a", b"b", b"c"):
            self.assertTrue(lsm.bloom_maybe(bloom, key))
        decoded = lsm.decode_sstable(data)
        self.assertEqual(decoded, entries([(b"a", b"1"), (b"b", None), (b"c", b"")]))

        empty = lsm.encode_sstable(())
        self.assertEqual(len(empty), 24 + 32)
        self.assertEqual(lsm.decode_sstable(empty), ())
        self.assertEqual(lsm.encode_sstable(decoded), data)

        # Multi-block packing: 20 records of 4+32+100 bytes each.
        many = tuple(lsm.Entry(("%02d" % i).encode() + b"k" * 30,
                               b"v" * 100) for i in range(20))
        big = lsm.encode_sstable(many)
        big_blocks = lsm.SSTABLE_HEADER.unpack_from(big, 0)[5]
        self.assertGreater(big_blocks, 1)
        self.assertEqual(len(big), 24 + big_blocks * 1024 + 32)
        self.assertEqual(lsm.decode_sstable(big), many)

        for bad in (
            (lsm.Entry(b"b", b"1"), lsm.Entry(b"a", b"2")),
            (lsm.Entry(b"a", b"1"), lsm.Entry(b"a", b"2")),
            (lsm.Entry(b"", b"1"),),
            (lsm.Entry(b"a", b"x" * 129),),
            ("not-entry",),
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(lsm.LsmError):
                    lsm.encode_sstable(bad)
        with self.assertRaises(lsm.LsmError):
            lsm.encode_sstable("text")
        oversized = tuple(lsm.Entry(("%04d" % i).encode(), b"x" * 128)
                          for i in range(500))
        with self.assertRaises(lsm.LsmError):
            lsm.encode_sstable(oversized)

    def test_sstable_decode_rejects_corruption(self):
        data = lsm.encode_sstable(entries([(b"a", b"1"), (b"b", b"2")]))
        bad_inputs = [
            b"", data[:23], data + b"\x00", data[:-1],
            b"BADMAG" + data[6:],
            data[:6] + b"\x02" + data[7:],
            data[:7] + b"\x01" + data[8:],
            data[:8] + struct.pack("<H", 512) + data[10:],
            data[:18] + struct.pack("<H", 16) + data[20:],
            data[:20] + b"\x00\x00\x00\x01" + data[24:],
            data[:10] + struct.pack("<I", 99) + data[14:],
            data[:24 + 1024] + bytes([data[24 + 1024] ^ 1])
            + data[24 + 1025:],
            data[:24 + 10] + b"\x01" + data[24 + 11:],
            b"\x00" + data[1:],
            b"text",
        ]
        for bad in bad_inputs:
            with self.subTest(size=len(bad)):
                with self.assertRaises(lsm.LsmError):
                    lsm.decode_sstable(bad)
        # Non-canonical extra all-zero block before the real block.
        blocks = lsm.SSTABLE_HEADER.unpack_from(data, 0)[5]
        noncanon = bytearray(data)
        noncanon[14:18] = struct.pack("<I", blocks + 1)
        noncanon = bytes(noncanon[:24]) + b"\0" * 1024 + bytes(noncanon[24:])
        with self.assertRaises(lsm.LsmError):
            lsm.decode_sstable(noncanon)
        # Entry count mismatch.
        wrong_count = bytearray(data)
        wrong_count[10:14] = struct.pack("<I", 7)
        with self.assertRaises(lsm.LsmError):
            lsm.decode_sstable(bytes(wrong_count))


class BloomTests(unittest.TestCase):
    def test_bloom_filter_membership_and_bounds(self):
        keys = [b"alpha", b"beta", b"gamma", b"delta"]
        bits = lsm.bloom_filter(keys)
        self.assertEqual(len(bits), lsm.BLOOM_BYTES)
        self.assertEqual(bits, lsm.bloom_filter(keys))
        self.assertEqual(lsm.bloom_filter(()), b"\0" * lsm.BLOOM_BYTES)
        for key in keys:
            self.assertTrue(lsm.bloom_maybe(bits, key))
        absent_false = [key for key in (b"one", b"two", b"three", b"four",
                                        b"five", b"absent")
                        if not lsm.bloom_maybe(bits, key)]
        self.assertTrue(absent_false)
        self.assertFalse(lsm.bloom_maybe(lsm.bloom_filter(()), b"anything"))
        with self.assertRaises(lsm.LsmError):
            lsm.bloom_maybe(b"\0" * 31, b"x")
        with self.assertRaises(lsm.LsmError):
            lsm.bloom_maybe(bits, b"")
        with self.assertRaises(lsm.LsmError):
            lsm.bloom_filter([b"x" * 33])


class EngineTests(unittest.TestCase):
    def test_put_get_delete_scan_and_validation(self):
        fs = lsm.MemoryFS()
        store = lsm.LsmStore(fs)
        store.put(b"b", b"2")
        store.put(b"a", b"1")
        store.put(b"c", b"")
        self.assertEqual(store.get(b"a"), b"1")
        self.assertEqual(store.get(b"c"), b"")
        self.assertIsNone(store.get(b"zz"))
        store.put(bytearray(b"a"), bytearray(b"9"))
        self.assertEqual(store.get(b"a"), b"9")
        store.delete(b"b")
        store.delete(b"missing")
        self.assertEqual(store.scan(), [(b"a", b"9"), (b"c", b"")])
        self.assertEqual(store.scan(start=b"a", end=b"c"), [(b"a", b"9")])
        self.assertEqual(store.scan(start=b"b"), [(b"c", b"")])
        self.assertEqual(store.scan(end=b"b"), [(b"a", b"9")])
        self.assertEqual(store.scan(b"a", b"a"), [])
        self.assertEqual(store.scan(b"z", b"zz"), [])
        st = store.stats()
        self.assertEqual(st["sstables"], 0)
        self.assertEqual(st["memtable_entries"], 4)
        self.assertGreater(st["wal_bytes"], 0)
        self.assertEqual(st["live_keys"], 2)

        bad_keys = [b"", b"k" * 33, "str", 42]
        for key in bad_keys:
            with self.subTest(key=key):
                with self.assertRaises(lsm.LsmError):
                    store.put(key, b"v")
                with self.assertRaises(lsm.LsmError):
                    store.get(key)
                with self.assertRaises(lsm.LsmError):
                    store.delete(key)
        for value in (b"v" * 129, "str", None, 42):
            with self.subTest(value=value):
                with self.assertRaises(lsm.LsmError):
                    store.put(b"k", value)
        with self.assertRaises(lsm.LsmError):
            store.scan(b"a" * 33)
        with self.assertRaises(lsm.LsmError):
            store.scan(end="x")
        with self.assertRaises(lsm.LsmError):
            store.scan(b"z", b"a")
        with self.assertRaises(lsm.LsmError):
            lsm.LsmStore(object())

    def test_wal_recovery_clean_truncated_and_corrupt(self):
        fs = lsm.MemoryFS()
        store = lsm.LsmStore(fs)
        store.put(b"k1", b"v1")
        store.put(b"k2", b"v2")
        store.delete(b"k1")
        self.assertEqual(lsm.LsmStore(fs.clone()).scan(), [(b"k2", b"v2")])

        wal = fs.read("wal.log")
        frames = [
            lsm.encode_wal_record(lsm.WalRecord(1, b"k1", b"v1")),
            lsm.encode_wal_record(lsm.WalRecord(2, b"k2", b"v2")),
            lsm.encode_wal_record(lsm.WalRecord(3, b"k1", None)),
        ]
        self.assertEqual(wal, b"".join(frames))
        ends = [len(frames[0]), len(frames[0]) + len(frames[1]), len(wal)]
        states = [
            [],
            [(b"k1", b"v1")],
            [(b"k1", b"v1"), (b"k2", b"v2")],
            [(b"k2", b"v2")],
        ]
        for cut in range(len(wal) + 1):
            with self.subTest(cut=cut):
                torn = fs.clone()
                torn.write("wal.log", wal[:cut])
                recovered = lsm.LsmStore(torn)
                expected_count = sum(1 for end in ends if end <= cut)
                self.assertEqual(recovered.scan(), states[expected_count])
                stored = torn.read("wal.log")
                if expected_count == 0 and cut > 0:
                    self.assertIsNone(stored)
                else:
                    self.assertEqual(stored, wal[:ends[expected_count - 1]]
                                     if expected_count else b"")
                recovered.put(b"new", b"after")
                self.assertEqual(recovered.get(b"new"), b"after")
                self.assertEqual(lsm.LsmStore(torn).get(b"new"), b"after")

        # A CRC failure in the middle discards that record and its tail.
        corrupt = fs.clone()
        raw = bytearray(wal)
        raw[ends[1] - 1] ^= 0xFF
        corrupt.write("wal.log", bytes(raw))
        recovered = lsm.LsmStore(corrupt)
        self.assertEqual(recovered.scan(), states[1])
        self.assertEqual(corrupt.read("wal.log"), wal[:ends[0]])

        # Trailing garbage is ignored and trimmed on open.
        garbage = fs.clone()
        garbage.write("wal.log", wal + b"torn-tail")
        recovered = lsm.LsmStore(garbage)
        self.assertEqual(recovered.scan(), states[3])
        self.assertEqual(garbage.read("wal.log"), wal)

        # Bad CRC at the first record drops the whole WAL.
        first_bad = fs.clone()
        raw = bytearray(frames[0])
        raw[-1] ^= 0xFF
        first_bad.write("wal.log", bytes(raw))
        self.assertEqual(lsm.LsmStore(first_bad).scan(), [])
        self.assertIsNone(first_bad.read("wal.log"))

        # A valid CRC with a non-contiguous sequence is rejected on open.
        bad_seq = lsm.MemoryFS()
        bad_seq.write("wal.log", lsm.encode_wal_record(
            lsm.WalRecord(2, b"k", b"v")))
        with self.assertRaises(lsm.LsmError):
            lsm.LsmStore(bad_seq)

    def test_flush_limits_manual_and_automatic(self):
        fs = lsm.MemoryFS()
        store = lsm.LsmStore(fs)
        self.assertIsNone(store.flush())
        store.put(b"a", b"1")
        store.put(b"b", b"2")
        self.assertEqual(store.flush(), 1)
        self.assertEqual(store.stats()["sstables"], 1)
        self.assertEqual(store.stats()["memtable_entries"], 0)
        self.assertIsNone(fs.read("wal.log"))
        self.assertEqual(sorted(fs.listdir()), ["sst-00000001.sst"])
        self.assertEqual(lsm.decode_sstable(fs.read("sst-00000001.sst")),
                         entries([(b"a", b"1"), (b"b", b"2")]))
        self.assertEqual(lsm.LsmStore(fs.clone()).scan(),
                         [(b"a", b"1"), (b"b", b"2")])

        # Automatic flush by 64-entry MemTable limit.
        auto = lsm.MemoryFS()
        store = lsm.LsmStore(auto)
        for i in range(63):
            store.put(("k%03d" % i).encode(), b"v")
        self.assertEqual(store.stats()["sstables"], 0)
        store.put(b"k063", b"v")
        self.assertEqual(store.stats()["sstables"], 1)
        self.assertEqual(store.stats()["memtable_entries"], 0)
        self.assertIsNone(auto.read("wal.log"))
        self.assertEqual(store.get(b"k063"), b"v")
        self.assertEqual(len(store.scan()), 64)

        # Automatic flush by 4096-byte limit (31 * 136 = 4216).
        by_bytes = lsm.MemoryFS()
        store = lsm.LsmStore(by_bytes)
        for i in range(30):
            store.put(("%04d" % i).encode(), b"x" * 128)
        self.assertEqual(store.stats()["sstables"], 0)
        store.put(b"0030", b"x" * 128)
        self.assertEqual(store.stats()["sstables"], 1)
        self.assertEqual(store.stats()["memtable_entries"], 0)
        self.assertEqual(store.get(b"0030"), b"x" * 128)

    def test_tombstone_flush_and_compaction_precedence(self):
        fs = lsm.MemoryFS()
        store = lsm.LsmStore(fs)
        # Four SSTables: values, overwrite, tombstone, another value.
        store.put(b"a", b"old")
        store.put(b"b", b"old")
        store.flush()
        store.put(b"a", b"new")
        store.flush()
        store.delete(b"b")
        store.flush()
        store.put(b"c", b"1")
        store.flush()
        self.assertEqual(store.stats()["sst_generations"], [1, 2, 3, 4])
        self.assertEqual(store.get(b"a"), b"new")
        self.assertIsNone(store.get(b"b"))
        self.assertEqual(store.scan(), [(b"a", b"new"), (b"c", b"1")])

        # Fifth table triggers 2-way merge of the two newest (4 and 5 -> 6).
        store.put(b"d", b"2")
        self.assertEqual(store.flush(), 5)
        st = store.stats()
        self.assertEqual(st["sstables"], 4)
        self.assertEqual(st["sst_generations"], [1, 2, 3, 6])
        self.assertEqual(sorted(fs.listdir()),
                         ["sst-00000001.sst", "sst-00000002.sst",
                          "sst-00000003.sst", "sst-00000006.sst"])
        self.assertEqual(store.scan(),
                         [(b"a", b"new"), (b"c", b"1"), (b"d", b"2")])

        # Delete a key whose older value sits in an old table; new merged
        # table retains the tombstone and suppresses the old value.
        store.delete(b"a")
        self.assertEqual(store.flush(), 7)
        st = store.stats()
        self.assertEqual(st["sstables"], 4)
        self.assertEqual(st["sst_generations"], [1, 2, 3, 8])
        self.assertIsNone(store.get(b"a"))
        self.assertEqual(store.scan(), [(b"c", b"1"), (b"d", b"2")])
        self.assertEqual(lsm.LsmStore(fs.clone()).scan(),
                         [(b"c", b"1"), (b"d", b"2")])
        # Decode merged table 8 and confirm tombstone retained.
        self.assertEqual(
            lsm.decode_sstable(fs.read("sst-00000008.sst")),
            entries([(b"a", None), (b"c", b"1"), (b"d", b"2")]))

    def test_stale_tmp_cleanup_and_open_errors(self):
        fs = lsm.MemoryFS()
        store = lsm.LsmStore(fs)
        store.put(b"k", b"v")
        store.flush()
        fs.write("sst-00000009.tmp", b"partial")
        fs.write("wal.log.tmp", b"partial")
        fs.write("unrelated.note", b"keep me")
        recovered = lsm.LsmStore(fs)
        self.assertEqual(recovered.scan(), [(b"k", b"v")])
        self.assertFalse(any(name.endswith(".tmp") for name in fs.listdir()))
        self.assertEqual(fs.read("unrelated.note"), b"keep me")

        bad = lsm.MemoryFS()
        bad.write("sst-00000001.sst", b"corrupt")
        with self.assertRaises(lsm.LsmError):
            lsm.LsmStore(bad)
        zero = lsm.MemoryFS()
        zero.write("sst-00000000.sst", lsm.encode_sstable(()))
        with self.assertRaises(lsm.LsmError):
            lsm.LsmStore(zero)
        huge = lsm.MemoryFS()
        huge.write("wal.log", b"x" * (lsm.MAX_WAL_BYTES + 1))
        with self.assertRaises(lsm.LsmError):
            lsm.LsmStore(huge)

        max_store_fs = lsm.MemoryFS()
        max_store = lsm.LsmStore(max_store_fs)
        max_store.put(b"k" * 32, b"v" * 128)
        self.assertEqual(max_store.get(b"k" * 32), b"v" * 128)
        self.assertEqual(lsm.LsmStore(max_store_fs.clone()).get(b"k" * 32),
                         b"v" * 128)


class CrashTests(unittest.TestCase):
    class RecordingFS(lsm.MemoryFS):
        def __init__(self):
            super().__init__()
            self.record = False
            self.snapshots = []

        def _snap(self):
            if self.record:
                self.snapshots.append(dict(self.files))

        def write(self, name, data):
            super().write(name, data)
            self._snap()

        def append(self, name, data):
            super().append(name, data)
            self._snap()

        def rename(self, src, dst):
            super().rename(src, dst)
            self._snap()

        def unlink(self, name):
            super().unlink(name)
            self._snap()

    def _replay_all(self, snapshots, expected):
        self.assertTrue(snapshots)
        for index, files in enumerate(snapshots):
            with self.subTest(snapshot=index):
                fs = lsm.MemoryFS()
                fs.files = dict(files)
                recovered = lsm.LsmStore(fs)
                self.assertEqual(recovered.scan(), expected)
                recovered.put(b"z-after", b"ok")
                self.assertEqual(recovered.get(b"z-after"), b"ok")

    def test_power_loss_flush_snapshots(self):
        fs = self.RecordingFS()
        store = lsm.LsmStore(fs)
        for i in range(5):
            store.put(("k%d" % i).encode(), ("v%d" % i).encode())
        expected = store.scan()
        fs.snapshots = []
        fs.record = True
        store.flush()
        fs.record = False
        self.assertTrue(any(name.endswith(".sst") for name in fs.files))
        self._replay_all(fs.snapshots, expected)

    def test_power_loss_automatic_flush_and_compaction_snapshots(self):
        fs = self.RecordingFS()
        store = lsm.LsmStore(fs)
        for i in range(63):
            store.put(("k%03d" % i).encode(), b"v")
        fs.snapshots = []
        fs.record = True
        store.put(b"k063", b"v")
        fs.record = False
        expected = store.scan()
        self.assertEqual(store.stats()["sstables"], 1)
        self._replay_all(fs.snapshots, expected)

        # Build four SSTables, then watch every mutation during flush #5 and
        # the resulting 2-way compaction.
        cfs = self.RecordingFS()
        cstore = lsm.LsmStore(cfs)
        for i in range(4):
            cstore.put(("a%d" % i).encode(), ("v%d" % i).encode())
            cstore.flush()
        cstore.put(b"a4", b"v4")
        expected = cstore.scan()
        cfs.snapshots = []
        cfs.record = True
        cstore.flush()
        cfs.record = False
        self.assertEqual(cstore.stats()["sst_generations"], [1, 2, 3, 6])
        self._replay_all(cfs.snapshots, expected)


class DiskAndCliTests(unittest.TestCase):
    def run_tool(self, *args, cwd=None):
        return subprocess.run(
            [sys.executable, "-I", "-B", MODULE_PATH] + list(args),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False,
            cwd=cwd)

    def test_disk_fs_and_cli(self):
        with tempfile.TemporaryDirectory(prefix="a2-2177-cli-") as tmp:
            store_dir = os.path.join(tmp, "store")
            res = self.run_tool("--dir", store_dir, "put", "alpha", "one")
            self.assertEqual((res.returncode, res.stdout, res.stderr),
                             (0, b"", b""))
            res = self.run_tool("--dir", store_dir, "put", "beta", "two")
            self.assertEqual(res.returncode, 0, res.stderr)
            res = self.run_tool("--dir", store_dir, "get", "alpha")
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout, b"one")
            res = self.run_tool("--dir", store_dir, "scan")
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                res.stdout.decode("ascii"),
                "616c706861\t6f6e65\n62657461\t74776f\n")
            res = self.run_tool("--dir", store_dir, "scan", "b", "c")
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout.decode("ascii"), "62657461\t74776f\n")
            res = self.run_tool("--dir", store_dir, "del", "beta")
            self.assertEqual(res.returncode, 0, res.stderr)
            res = self.run_tool("--dir", store_dir, "get", "beta")
            self.assertEqual(res.returncode, 1)
            self.assertEqual(res.stdout, b"")
            self.assertEqual(res.stderr, b"a2lsm: key not found\n")
            res = self.run_tool("--dir", store_dir, "stats")
            self.assertEqual(res.returncode, 0, res.stderr)
            obj = json.loads(res.stdout.decode("utf-8"))
            self.assertEqual(obj["sstables"], 0)
            self.assertEqual(obj["live_keys"], 1)

            # Invalid CLI values and bounds exit 2 with prefix.
            for args in (
                ("put", "", "x"),
                ("put", "k", "v" * 129),
                ("scan", "z", "a"),
                ("get", "k" * 33),
            ):
                res = self.run_tool("--dir", store_dir, *args)
                self.assertEqual(res.returncode, 2)
                self.assertEqual(res.stdout, b"")
                self.assertTrue(res.stderr.startswith(b"a2lsm: "))

            # Direct DiskFS flush produces a real SSTable and no WAL.
            direct = lsm.LsmStore.open(store_dir)
            direct.put(b"gamma", b"three")
            self.assertEqual(direct.flush(), 1)
            files = sorted(os.listdir(store_dir))
            self.assertEqual(files, ["sst-00000001.sst"])
            res = self.run_tool("--dir", store_dir, "get", "gamma")
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout, b"three")
            res = self.run_tool("--dir", store_dir, "scan")
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                res.stdout.decode("ascii"),
                "616c706861\t6f6e65\n67616d6d61\t7468726565\n")
        self.assertFalse(os.path.exists(tmp))

    def test_noniterable_inputs_raise_lsm_error(self):
        for bad in (None, 123):
            with self.assertRaises(lsm.LsmError, msg=repr(bad)):
                lsm.encode_sstable(bad)
            with self.assertRaises(lsm.LsmError, msg=repr(bad)):
                lsm.bloom_filter(bad)
        with self.assertRaises(lsm.LsmError):
            lsm.bloom_filter(b"abc")
        with self.assertRaises(lsm.LsmError):
            lsm.DiskFS(None)
        with self.assertRaises(lsm.LsmError):
            lsm.DiskFS(b"/tmp/a2lsm-bytes-dir")

    def test_cli_json_output_and_errors(self):
        with tempfile.TemporaryDirectory(prefix="a2-2273-cli-") as tmp:
            store_dir = os.path.join(tmp, "store")

            def run(*args):
                return self.run_tool("--json", "--dir", store_dir, *args)
            res = run("put", "alpha", "one")
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(json.loads(res.stdout.decode("utf-8")),
                             {"command": "put", "status": "ok"})
            res = run("get", "alpha")
            self.assertEqual(json.loads(res.stdout.decode("utf-8")), {
                "key_hex": b"alpha".hex(), "value_hex": b"one".hex()})
            res = run("scan")
            self.assertEqual(json.loads(res.stdout.decode("utf-8")), {
                "entries": [[b"alpha".hex(), b"one".hex()]]})
            res = run("get", "missing")
            self.assertEqual(res.returncode, 1)
            self.assertEqual(res.stdout, b"")
            self.assertEqual(json.loads(res.stderr.decode("utf-8")),
                             {"error": "key not found"})
            res = run("get", "k" * 33)
            self.assertEqual(res.returncode, 2)
            self.assertIn("error",
                          json.loads(res.stderr.decode("utf-8")))
            res = run("del", "alpha")
            self.assertEqual(json.loads(res.stdout.decode("utf-8")),
                             {"command": "del", "status": "ok"})

    def test_stdlib_only_imports(self):
        with open(MODULE_PATH, "r", encoding="utf-8") as handle:
            tree = ast.parse(handle.read(), MODULE_PATH)
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imports.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module:
                imports.add(node.module.split(".")[0])
        self.assertEqual(imports, {
            "__future__", "argparse", "json", "os", "re", "struct", "sys",
            "zlib", "dataclasses", "typing"})
        self.assertNotIn("socket", imports)
        self.assertNotIn("ssl", imports)


if __name__ == "__main__":
    unittest.main(verbosity=2)
