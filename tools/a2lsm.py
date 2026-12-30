#!/usr/bin/env python3
"""a2lsm -- Pebble-lite LSM-tree KV host reference for a 64K-class guest.

Host reference engine for the design in docs/architecture/a2lsm.md.

A store directory is a flat set of files:
  wal.log             sequential WAL records (seq, op, key, value, CRC32)
  sst-NNNNNNNN.sst    immutable SSTable: 24-byte header + 1 KiB data
                      blocks + 32-byte Bloom filter
  *.tmp               in-flight flush/compaction temp files, discarded
                      and cleaned on open

Operations: put / get / delete (CLI ``del``) / scan.  Every write appends a
CRC-protected WAL record before returning.  When the 4 KiB / 64-entry
MemTable limit is reached, flush writes a sorted SSTable through a temp file
and atomic rename, then unlinks wal.log.  When more than four SSTables
exist, 2-way compaction merges the two newest into a new temp -> rename and
unlinks both inputs.  Writes are byte strings: keys 1..32 bytes, values
0..128 bytes; None in an Entry/WalRecord is a deletion tombstone.

Stdlib only.  No sockets, no cryptography (CRC32 is error detection only),
no guest code.  Run tests: python3 -I -B tools/test-a2lsm.py
"""
from __future__ import annotations

import argparse
import json
import os
import re
import struct
import sys
import zlib
from dataclasses import dataclass
from typing import Iterable, Optional

__all__ = [
    "LsmError", "Entry", "WalRecord", "MemoryFS", "DiskFS", "LsmStore",
    "encode_wal_record", "decode_wal_records", "bloom_filter", "bloom_maybe",
    "encode_sstable", "decode_sstable",
    "MAX_KEY_BYTES", "MAX_VALUE_BYTES", "MEMTABLE_LIMIT_BYTES",
    "MEMTABLE_MAX_ENTRIES", "COMPACTION_TRIGGER", "SSTABLE_BLOCK_SIZE",
    "SSTABLE_HEADER_SIZE", "BLOOM_BYTES", "BLOOM_HASHES",
    "MAX_SSTABLE_BYTES", "MAX_WAL_BYTES", "WAL_PUT", "WAL_DEL",
]

MAX_KEY_BYTES = 32
MAX_VALUE_BYTES = 128
MEMTABLE_LIMIT_BYTES = 4096
MEMTABLE_MAX_ENTRIES = 64
COMPACTION_TRIGGER = 4
SSTABLE_BLOCK_SIZE = 1024
SSTABLE_HEADER_SIZE = 24
BLOOM_BYTES = 32
BLOOM_HASHES = 3
MAX_SSTABLE_BYTES = 65536
MAX_WAL_BYTES = 65536

WAL_PUT = 1
WAL_DEL = 2
SSTABLE_MAGIC = b"A2SST1"
SSTABLE_VERSION = 1
WAL_HEADER = struct.Struct("<IBBH")       # seq, op, key_len, value_len
WAL_CRC = struct.Struct("<I")
SSTABLE_HEADER = struct.Struct("<6sBBHIIHI")
SSTABLE_ENTRY_HEADER = struct.Struct("<BBH")  # op, key_len, value_len
SSTABLE_NAME_RE = re.compile(r"^sst-(\d{8})\.sst$")
WAL_NAME = "wal.log"
_SST_TMP_SUFFIX = ".tmp"


class LsmError(ValueError):
    """Invalid API value, corrupt store file, or unsupported file state."""


@dataclass(frozen=True)
class Entry:
    """One SSTable/MemTable entry; value None is a deletion tombstone."""

    key: bytes
    value: Optional[bytes]

    @property
    def is_tombstone(self) -> bool:
        return self.value is None


@dataclass(frozen=True)
class WalRecord:
    """One sequential WAL record; value None is a deletion tombstone."""

    seq: int
    key: bytes
    value: Optional[bytes]

    @property
    def is_delete(self) -> bool:
        return self.value is None


def _as_bytes(data, what: str) -> bytes:
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise LsmError("%s must be bytes-like" % what)
    return bytes(data)


def _check_key(key) -> bytes:
    raw = _as_bytes(key, "key")
    if not 1 <= len(raw) <= MAX_KEY_BYTES:
        raise LsmError(
            "key length must be 1..%d bytes, got %d"
            % (MAX_KEY_BYTES, len(raw)))
    return raw


def _check_value(value) -> bytes:
    raw = _as_bytes(value, "value")
    if len(raw) > MAX_VALUE_BYTES:
        raise LsmError(
            "value length must be 0..%d bytes, got %d"
            % (MAX_VALUE_BYTES, len(raw)))
    return raw


def _check_entry(entry) -> Entry:
    if not isinstance(entry, Entry):
        raise LsmError("expected Entry, got %r" % (type(entry).__name__,))
    key = _check_key(entry.key)
    if entry.value is None:
        return Entry(key, None)
    return Entry(key, _check_value(entry.value))


def _entry_bytes(entry: Entry) -> int:
    val_len = 0 if entry.value is None else len(entry.value)
    return SSTABLE_ENTRY_HEADER.size + len(entry.key) + val_len


def _fnv1a(key: bytes, basis: int) -> int:
    h = basis & 0xFFFFFFFF
    for byte in key:
        h ^= byte
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h


def bloom_filter(keys) -> bytes:
    """Build the 32-byte (256-bit, 3-hash) Bloom filter for keys."""
    bits = bytearray(BLOOM_BYTES)
    if isinstance(keys, (bytes, bytearray, memoryview, str)):
        raise LsmError("keys must be an iterable of byte keys")
    try:
        key_list = list(keys)
    except TypeError as exc:
        raise LsmError("keys must be an iterable of byte keys") from exc
    for key in key_list:
        raw = _check_key(key)
        h1 = _fnv1a(raw, 0x811C9DC5)
        h2 = _fnv1a(raw, 0x9E3779B9)
        for i in range(BLOOM_HASHES):
            idx = (h1 + i * h2) % (BLOOM_BYTES * 8)
            bits[idx // 8] |= 1 << (idx % 8)
    return bytes(bits)


def bloom_maybe(bits, key) -> bool:
    """Query the Bloom filter; false means definitely absent."""
    raw_bits = _as_bytes(bits, "bloom filter")
    if len(raw_bits) != BLOOM_BYTES:
        raise LsmError("bloom filter must be %d bytes" % BLOOM_BYTES)
    raw = _check_key(key)
    h1 = _fnv1a(raw, 0x811C9DC5)
    h2 = _fnv1a(raw, 0x9E3779B9)
    for i in range(BLOOM_HASHES):
        idx = (h1 + i * h2) % (BLOOM_BYTES * 8)
        if not raw_bits[idx // 8] & (1 << (idx % 8)):
            return False
    return True


def encode_wal_record(record) -> bytes:
    """Encode one WAL frame: header + key + value + CRC32 (CRC over body)."""
    if not isinstance(record, WalRecord):
        raise LsmError("encode_wal_record expects a WalRecord")
    if isinstance(record.seq, bool) or not isinstance(record.seq, int):
        raise LsmError("WAL seq must be an integer")
    if not 1 <= record.seq <= 0xFFFFFFFF:
        raise LsmError("WAL seq out of uint32 range")
    key = _check_key(record.key)
    if record.value is None:
        op = WAL_DEL
        value = b""
    else:
        op = WAL_PUT
        value = _check_value(record.value)
    header = WAL_HEADER.pack(record.seq, op, len(key), len(value))
    body = header + key + value
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return body + WAL_CRC.pack(crc)


def decode_wal_records(data):
    """Decode the valid prefix of a WAL byte stream.

    Returns (records, consumed_bytes).  A truncated header/body, bad op/length
    header, or CRC mismatch marks the start of a torn/corrupt tail and stops
    decoding; bytes after consumed_bytes are ignored by recovery.  A valid
    CRC with non-increasing sequence numbers raises LsmError.
    """
    buf = _as_bytes(data, "WAL bytes")
    off = 0
    records = []
    while off < len(buf):
        remaining = len(buf) - off
        if remaining < WAL_HEADER.size:
            break
        seq, op, key_len, value_len = WAL_HEADER.unpack_from(buf, off)
        if (seq == 0 or op not in (WAL_PUT, WAL_DEL)
                or not 1 <= key_len <= MAX_KEY_BYTES
                or value_len > MAX_VALUE_BYTES
                or (op == WAL_DEL and value_len != 0)):
            break
        total = WAL_HEADER.size + key_len + value_len + WAL_CRC.size
        if remaining < total:
            break
        body_end = off + WAL_HEADER.size + key_len + value_len
        stored_crc = WAL_CRC.unpack_from(buf, body_end)[0]
        if stored_crc != (zlib.crc32(buf[off:body_end]) & 0xFFFFFFFF):
            break
        key_start = off + WAL_HEADER.size
        key = buf[key_start:key_start + key_len]
        value = None
        if op == WAL_PUT:
            value = buf[key_start + key_len:body_end]
        if records and seq <= records[-1].seq:
            raise LsmError("WAL sequence numbers must strictly increase")
        records.append(WalRecord(seq, key, value))
        off += total
    return tuple(records), off


def encode_sstable(entries) -> bytes:
    """Encode sorted unique Entry records as an immutable SSTable file."""
    if isinstance(entries, (bytes, bytearray, memoryview, str)):
        raise LsmError("entries must be an iterable of Entry")
    items = []
    try:
        entry_list = list(entries)
    except TypeError as exc:
        raise LsmError("entries must be an iterable of Entry") from exc
    for raw in entry_list:
        entry = _check_entry(raw)
        if items and entry.key <= items[-1].key:
            raise LsmError("SSTable keys must be strictly increasing")
        items.append(entry)
    if len(items) > 0xFFFFFFFF:
        raise LsmError("too many SSTable entries")
    blocks = []
    current = bytearray()
    for entry in items:
        value = b"" if entry.value is None else entry.value
        op = WAL_DEL if entry.value is None else WAL_PUT
        record = (SSTABLE_ENTRY_HEADER.pack(op, len(entry.key), len(value))
                  + entry.key + value)
        if len(record) > SSTABLE_BLOCK_SIZE:
            raise LsmError("entry does not fit in 1 KiB block")
        if len(current) + len(record) > SSTABLE_BLOCK_SIZE:
            current.extend(b"\0" * (SSTABLE_BLOCK_SIZE - len(current)))
            blocks.append(bytes(current))
            current = bytearray()
        current.extend(record)
    if current:
        current.extend(b"\0" * (SSTABLE_BLOCK_SIZE - len(current)))
        blocks.append(bytes(current))
    bloom = bloom_filter(e.key for e in items)
    header = SSTABLE_HEADER.pack(
        SSTABLE_MAGIC, SSTABLE_VERSION, 0, SSTABLE_BLOCK_SIZE, len(items),
        len(blocks), BLOOM_BYTES, 0)
    data = header + b"".join(blocks) + bloom
    if len(data) > MAX_SSTABLE_BYTES:
        raise LsmError(
            "SSTable exceeds %d bytes (%d)" % (MAX_SSTABLE_BYTES, len(data)))
    return data


def decode_sstable(data):
    """Strictly decode one canonical SSTable file into a tuple of Entries."""
    buf = _as_bytes(data, "SSTable bytes")
    if len(buf) < SSTABLE_HEADER_SIZE:
        raise LsmError("truncated SSTable header")
    if len(buf) > MAX_SSTABLE_BYTES:
        raise LsmError("SSTable exceeds %d bytes" % MAX_SSTABLE_BYTES)
    (magic, version, reserved1, block_size, entry_count, data_blocks,
     bloom_bytes, reserved2) = SSTABLE_HEADER.unpack_from(buf, 0)
    if magic != SSTABLE_MAGIC:
        raise LsmError("bad SSTable magic")
    if version != SSTABLE_VERSION:
        raise LsmError("unsupported SSTable version %d" % version)
    if reserved1 != 0 or reserved2 != 0:
        raise LsmError("nonzero SSTable reserved field")
    if block_size != SSTABLE_BLOCK_SIZE:
        raise LsmError("unexpected SSTable block size %d" % block_size)
    if bloom_bytes != BLOOM_BYTES:
        raise LsmError("unexpected SSTable bloom size %d" % bloom_bytes)
    data_end = SSTABLE_HEADER_SIZE + data_blocks * SSTABLE_BLOCK_SIZE
    expected_len = data_end + BLOOM_BYTES
    if expected_len > MAX_SSTABLE_BYTES:
        raise LsmError("SSTable length exceeds cap")
    if len(buf) != expected_len:
        raise LsmError(
            "SSTable length mismatch: expected %d, got %d"
            % (expected_len, len(buf)))
    entries = []
    for block_index in range(data_blocks):
        start = SSTABLE_HEADER_SIZE + block_index * SSTABLE_BLOCK_SIZE
        block = buf[start:start + SSTABLE_BLOCK_SIZE]
        at = 0
        while at < SSTABLE_BLOCK_SIZE:
            op = block[at]
            if op == 0:
                if any(block[at:]):
                    raise LsmError("nonzero SSTable block padding")
                break
            if at + SSTABLE_ENTRY_HEADER.size > SSTABLE_BLOCK_SIZE:
                raise LsmError("truncated SSTable entry header")
            op, key_len, value_len = SSTABLE_ENTRY_HEADER.unpack_from(block, at)
            if op not in (WAL_PUT, WAL_DEL):
                raise LsmError("invalid SSTable entry op %d" % op)
            if not 1 <= key_len <= MAX_KEY_BYTES:
                raise LsmError("invalid SSTable entry key length")
            if value_len > MAX_VALUE_BYTES:
                raise LsmError("invalid SSTable entry value length")
            if op == WAL_DEL and value_len != 0:
                raise LsmError("tombstone SSTable entry has value bytes")
            size = SSTABLE_ENTRY_HEADER.size + key_len + value_len
            if at + size > SSTABLE_BLOCK_SIZE:
                raise LsmError("SSTable entry crosses 1 KiB block boundary")
            key_start = at + SSTABLE_ENTRY_HEADER.size
            key = block[key_start:key_start + key_len]
            value = None
            if op == WAL_PUT:
                value = block[key_start + key_len:key_start + key_len + value_len]
            if entries and key <= entries[-1].key:
                raise LsmError("SSTable keys not strictly increasing")
            entries.append(Entry(key, value))
            at += size
    if len(entries) != entry_count:
        raise LsmError(
            "SSTable entry count mismatch: header %d, decoded %d"
            % (entry_count, len(entries)))
    stored_bloom = buf[data_end:data_end + BLOOM_BYTES]
    if stored_bloom != bloom_filter(e.key for e in entries):
        raise LsmError("SSTable Bloom filter mismatch")
    canonical = encode_sstable(entries)
    if canonical != buf:
        raise LsmError("non-canonical SSTable block layout or padding")
    return tuple(entries)


def _check_fs_name(name) -> str:
    if not isinstance(name, str) or not name:
        raise LsmError("file name must be a non-empty string")
    if ("/" in name or "\\" in name or "\x00" in name
            or name in (".", "..")):
        raise LsmError("invalid flat store file name %r" % name)
    return name


class MemoryFS:
    """Deterministic in-memory flat filesystem for tests/crash snapshots."""

    def __init__(self):
        self.files = {}

    def clone(self):
        other = MemoryFS()
        other.files = dict(self.files)
        return other

    def listdir(self):
        return sorted(self.files)

    def read(self, name):
        _check_fs_name(name)
        data = self.files.get(name)
        return None if data is None else bytes(data)

    def write(self, name, data):
        self.files[_check_fs_name(name)] = _as_bytes(data, "file data")

    def append(self, name, data):
        name = _check_fs_name(name)
        part = _as_bytes(data, "file data")
        self.files[name] = self.files.get(name, b"") + part

    def rename(self, src, dst):
        src = _check_fs_name(src)
        dst = _check_fs_name(dst)
        if src not in self.files:
            raise LsmError("rename source missing: %s" % src)
        self.files[dst] = self.files.pop(src)

    def unlink(self, name):
        self.files.pop(_check_fs_name(name), None)


class DiskFS:
    """Real-directory flat filesystem with fsync and atomic os.replace."""

    def __init__(self, directory):
        try:
            self.directory = os.fspath(directory)
        except TypeError as exc:
            raise LsmError(
                "store directory must be a path string") from exc
        if isinstance(self.directory, bytes):
            raise LsmError("store directory must be a path string")
        try:
            os.makedirs(self.directory, exist_ok=True)
        except OSError as exc:
            raise LsmError(
                "cannot create store directory %s: %s"
                % (self.directory, exc)) from exc

    def _path(self, name):
        return os.path.join(self.directory, _check_fs_name(name))

    def listdir(self):
        try:
            return sorted(name for name in os.listdir(self.directory)
                          if os.path.isfile(os.path.join(self.directory, name)))
        except OSError as exc:
            raise LsmError("cannot list store directory: %s" % exc) from exc

    def read(self, name):
        path = self._path(name)
        try:
            with open(path, "rb") as handle:
                return handle.read()
        except FileNotFoundError:
            return None
        except OSError as exc:
            raise LsmError("read %s: %s" % (name, exc)) from exc

    def write(self, name, data):
        path = self._path(name)
        raw = _as_bytes(data, "file data")
        try:
            with open(path, "wb") as handle:
                handle.write(raw)
                handle.flush()
                os.fsync(handle.fileno())
        except OSError as exc:
            raise LsmError("write %s: %s" % (name, exc)) from exc

    def append(self, name, data):
        path = self._path(name)
        raw = _as_bytes(data, "file data")
        try:
            with open(path, "ab") as handle:
                handle.write(raw)
                handle.flush()
                os.fsync(handle.fileno())
        except OSError as exc:
            raise LsmError("append %s: %s" % (name, exc)) from exc

    def _fsync_dir(self):
        try:
            fd = os.open(self.directory, os.O_RDONLY)
            try:
                os.fsync(fd)
            finally:
                os.close(fd)
        except OSError:
            pass

    def rename(self, src, dst):
        src_path = self._path(src)
        dst_path = self._path(dst)
        try:
            os.replace(src_path, dst_path)
        except OSError as exc:
            raise LsmError("rename %s -> %s: %s" % (src, dst, exc)) from exc
        self._fsync_dir()

    def unlink(self, name):
        path = self._path(name)
        try:
            os.unlink(path)
        except FileNotFoundError:
            return
        except OSError as exc:
            raise LsmError("unlink %s: %s" % (name, exc)) from exc
        self._fsync_dir()


class LsmStore:
    """Deterministic Pebble-lite LSM KV store over a flat filesystem."""

    def __init__(self, fs):
        if not isinstance(fs, (MemoryFS, DiskFS)):
            raise LsmError("fs must be MemoryFS or DiskFS")
        self.fs = fs
        self._memtable = {}
        self._memtable_bytes = 0
        self._sstables = []
        self._sst_entries = {}
        self._sst_bloom = {}
        self._wal_seq = 1
        self._recover()

    @classmethod
    def open(cls, directory):
        return cls(DiskFS(directory))

    def _put_memtable(self, entry: Entry):
        old = self._memtable.get(entry.key)
        if old is not None:
            self._memtable_bytes -= _entry_bytes(old)
        self._memtable[entry.key] = entry
        self._memtable_bytes += _entry_bytes(entry)

    def _parse_generation(self, name):
        match = SSTABLE_NAME_RE.match(name)
        if match is None:
            return None
        gen = int(match.group(1), 10)
        if gen <= 0:
            raise LsmError("invalid SSTable generation in %s" % name)
        return gen

    def _load_sstable(self, gen):
        name = "sst-%08d.sst" % gen
        raw = self.fs.read(name)
        if raw is None:
            raise LsmError("missing SSTable %s" % name)
        entries = decode_sstable(raw)
        self._sst_entries[gen] = entries
        self._sst_bloom[gen] = bloom_filter(e.key for e in entries)

    def _recover(self):
        names = self.fs.listdir()
        for name in names:
            if name.endswith(_SST_TMP_SUFFIX):
                self.fs.unlink(name)
        generations = []
        for name in names:
            gen = self._parse_generation(name)
            if gen is not None:
                generations.append(gen)
        generations.sort()
        if len(set(generations)) != len(generations):
            raise LsmError("duplicate SSTable generation")
        self._sstables = generations
        for gen in generations:
            self._load_sstable(gen)

        raw = self.fs.read(WAL_NAME)
        if raw is None:
            self._wal_seq = 1
            return
        if len(raw) > MAX_WAL_BYTES:
            raise LsmError("WAL exceeds %d bytes" % MAX_WAL_BYTES)
        records, valid_len = decode_wal_records(raw)
        for index, record in enumerate(records):
            if record.seq != index + 1:
                raise LsmError(
                    "WAL sequence must start at 1 and increase by 1")
            self._put_memtable(Entry(record.key, record.value))
        self._wal_seq = len(records) + 1
        if self._memtable:
            try:
                encode_sstable(tuple(sorted(
                    self._memtable.values(), key=lambda e: e.key)))
            except LsmError as exc:
                raise LsmError(
                    "recovered WAL MemTable cannot fit one SSTable: %s" % exc
                ) from exc
        if valid_len != len(raw):
            if valid_len == 0:
                self.fs.unlink(WAL_NAME)
            else:
                tmp = WAL_NAME + _SST_TMP_SUFFIX
                self.fs.write(tmp, raw[:valid_len])
                self.fs.rename(tmp, WAL_NAME)

    def _append_wal(self, entry: Entry):
        if self._wal_seq > 0xFFFFFFFF:
            raise LsmError("WAL sequence exhausted")
        record = WalRecord(self._wal_seq, entry.key, entry.value)
        frame = encode_wal_record(record)
        self.fs.append(WAL_NAME, frame)
        self._wal_seq += 1

    def _max_generation(self) -> int:
        return self._sstables[-1] if self._sstables else 0

    def _write_sstable(self, entries):
        data = encode_sstable(entries)
        gen = self._max_generation() + 1
        if gen > 99999999:
            raise LsmError("SSTable generation exhausted")
        tmp = "sst-%08d%s" % (gen, _SST_TMP_SUFFIX)
        final = "sst-%08d.sst" % gen
        self.fs.write(tmp, data)
        self.fs.rename(tmp, final)
        self._sstables.append(gen)
        self._sstables.sort()
        self._sst_entries[gen] = tuple(entries)
        self._sst_bloom[gen] = bloom_filter(e.key for e in entries)
        return gen

    def flush(self):
        """Flush the MemTable to an immutable SSTable and unlink WAL."""
        if not self._memtable:
            return None
        entries = tuple(sorted(self._memtable.values(), key=lambda e: e.key))
        gen = self._write_sstable(entries)
        self.fs.unlink(WAL_NAME)
        self._memtable = {}
        self._memtable_bytes = 0
        self._wal_seq = 1
        while len(self._sstables) > COMPACTION_TRIGGER:
            self._compact_two_newest()
        return gen

    def _compact_two_newest(self):
        if len(self._sstables) < 2:
            return
        old_a, old_b = self._sstables[-2], self._sstables[-1]
        merged = {}
        for entry in self._sst_entries[old_a]:
            merged[entry.key] = entry
        for entry in self._sst_entries[old_b]:
            merged[entry.key] = entry
        entries = tuple(merged[key] for key in sorted(merged))
        new_gen = self._max_generation() + 1
        if new_gen > 99999999:
            raise LsmError("SSTable generation exhausted")
        data = encode_sstable(entries)
        tmp = "sst-%08d%s" % (new_gen, _SST_TMP_SUFFIX)
        final = "sst-%08d.sst" % new_gen
        self.fs.write(tmp, data)
        self.fs.rename(tmp, final)
        self.fs.unlink("sst-%08d.sst" % old_a)
        self.fs.unlink("sst-%08d.sst" % old_b)
        self._sstables = [g for g in self._sstables
                          if g not in (old_a, old_b)]
        self._sst_entries.pop(old_a, None)
        self._sst_entries.pop(old_b, None)
        self._sst_bloom.pop(old_a, None)
        self._sst_bloom.pop(old_b, None)
        self._sstables.append(new_gen)
        self._sstables.sort()
        self._sst_entries[new_gen] = entries
        self._sst_bloom[new_gen] = bloom_filter(e.key for e in entries)

    def _maybe_flush(self):
        if (self._memtable_bytes >= MEMTABLE_LIMIT_BYTES
                or len(self._memtable) >= MEMTABLE_MAX_ENTRIES):
            self.flush()

    def put(self, key, value):
        entry = Entry(_check_key(key), _check_value(value))
        self._append_wal(entry)
        self._put_memtable(entry)
        self._maybe_flush()

    def delete(self, key):
        entry = Entry(_check_key(key), None)
        self._append_wal(entry)
        self._put_memtable(entry)
        self._maybe_flush()

    def get(self, key):
        raw_key = _check_key(key)
        entry = self._memtable.get(raw_key)
        if entry is not None:
            return None if entry.value is None else bytes(entry.value)
        for gen in reversed(self._sstables):
            if not bloom_maybe(self._sst_bloom[gen], raw_key):
                continue
            for entry in self._sst_entries[gen]:
                if entry.key == raw_key:
                    return None if entry.value is None else bytes(entry.value)
                if entry.key > raw_key:
                    break
        return None

    def scan(self, start=None, end=None):
        if start is not None:
            start = _as_bytes(start, "scan start")
            if len(start) > MAX_KEY_BYTES:
                raise LsmError("scan start longer than %d bytes" % MAX_KEY_BYTES)
        if end is not None:
            end = _as_bytes(end, "scan end")
            if len(end) > MAX_KEY_BYTES:
                raise LsmError("scan end longer than %d bytes" % MAX_KEY_BYTES)
        if start is not None and end is not None and start > end:
            raise LsmError("scan start is greater than end")
        if start is not None and end is not None and start == end:
            return []
        latest = {}
        for gen in self._sstables:
            for entry in self._sst_entries[gen]:
                latest[entry.key] = entry
        for key, entry in self._memtable.items():
            latest[key] = entry
        results = []
        for key in sorted(latest):
            if start is not None and key < start:
                continue
            if end is not None and key >= end:
                break
            entry = latest[key]
            if entry.value is not None:
                results.append((key, bytes(entry.value)))
        return results

    def stats(self):
        raw = self.fs.read(WAL_NAME)
        return {
            "sstables": len(self._sstables),
            "sst_generations": list(self._sstables),
            "memtable_entries": len(self._memtable),
            "memtable_bytes": self._memtable_bytes,
            "wal_seq": self._wal_seq,
            "wal_bytes": 0 if raw is None else len(raw),
            "live_keys": len(self.scan()),
        }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="a2lsm.py",
        description="HOST-only Pebble-lite LSM KV reference (no guest code).")
    parser.add_argument("--dir", required=True, help="store directory")
    parser.add_argument("--json", action="store_true",
                        help="emit machine-readable JSON output")
    sub = parser.add_subparsers(dest="command", required=True)
    p_put = sub.add_parser("put")
    p_put.add_argument("key")
    p_put.add_argument("value")
    p_get = sub.add_parser("get")
    p_get.add_argument("key")
    p_del = sub.add_parser("del")
    p_del.add_argument("key")
    p_scan = sub.add_parser("scan")
    p_scan.add_argument("start", nargs="?")
    p_scan.add_argument("end", nargs="?")
    sub.add_parser("stats")
    args = parser.parse_args(argv)

    def text_bytes(value):
        try:
            return value.encode("utf-8")
        except UnicodeEncodeError as exc:
            raise LsmError("CLI argument is not valid UTF-8 text") from exc

    def emit(obj):
        print(json.dumps(obj, sort_keys=True, separators=(",", ":")))

    try:
        store = LsmStore.open(args.dir)
        if args.command == "put":
            store.put(text_bytes(args.key), text_bytes(args.value))
            if args.json:
                emit({"command": "put", "status": "ok"})
        elif args.command == "get":
            value = store.get(text_bytes(args.key))
            if value is None:
                if args.json:
                    print(json.dumps({"error": "key not found"},
                                     sort_keys=True,
                                     separators=(",", ":")),
                          file=sys.stderr)
                else:
                    print("a2lsm: key not found", file=sys.stderr)
                return 1
            if args.json:
                emit({"key_hex": text_bytes(args.key).hex(),
                      "value_hex": value.hex()})
            else:
                sys.stdout.buffer.write(value)
                sys.stdout.buffer.flush()
        elif args.command == "del":
            store.delete(text_bytes(args.key))
            if args.json:
                emit({"command": "del", "status": "ok"})
        elif args.command == "scan":
            start = None if args.start is None else text_bytes(args.start)
            end = None if args.end is None else text_bytes(args.end)
            rows = store.scan(start, end)
            if args.json:
                emit({"entries": [[k.hex(), v.hex()] for k, v in rows]})
            else:
                for key, value in rows:
                    print("%s\t%s" % (key.hex(), value.hex()))
        else:
            emit(store.stats())
    except (LsmError, OSError, ValueError) as exc:
        if args.json:
            print(json.dumps({"error": str(exc)}, sort_keys=True,
                             separators=(",", ":")), file=sys.stderr)
        else:
            print("a2lsm: %s" % exc, file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
