# a2lsm — minimal Pebble-lite LSM-tree KV host reference (A2-2177; A2-2475 hardening)

Status: **HOST reference/design + Go differential oracle (A2-2419)**. No
guest code, syscall, or ABI change. The Python reference is `tools/a2lsm.py`
(unit test oracle `tools/test-a2lsm.py`); the independent Go differential
oracle is `internal/a2lsm` + `cmd/a2lsm-oracle`. Both suites are wired into
`scripts/test-trunk-ci.sh --host-only` and `scripts/test-host-scripts.sh`.

Trunk already carries the Fun & Demo `a2sql` flat-file reference
(`docs/architecture/a2sql.md`, A2-2153 + DELETE delta A2-2172); no `a2lsm`
implementation, format, tool, or test existed on main. This is the missing
KV/LSM delta, sized for a future 12–16 KiB 65C02 guest implementation.

## 1. Goal, operations, and limits

`a2lsm` is a deliberately tiny LSM-tree key/value store for the Fun & Demo
track. A host store directory models the guest's flat filesystem:

- `put(key, value)` — append a WAL record, update the MemTable.
- `get(key)` — MemTable first, then SSTables newest-to-oldest; tombstones
  return "not found".
- `delete(key)` (CLI `del`) — write a tombstone WAL/SSTable entry.
- `scan(start=None, end=None)` — sorted ascending byte order, `start`
  inclusive, `end` exclusive; tombstones are suppressed.
- `flush()` — force the MemTable into an immutable SSTable (also triggered
  automatically at the MemTable limit).

Keys are non-empty byte strings of **1..32 bytes**; values are byte strings
of **0..128 bytes** (empty value is distinct from a tombstone). Byte strings
are compared lexicographically as unsigned bytes.

| Limit | Value | Purpose |
|---|---:|---|
| `MAX_KEY_BYTES` | 32 | bounded key buffer |
| `MAX_VALUE_BYTES` | 128 | bounded value buffer |
| `MEMTABLE_LIMIT_BYTES` | 4096 | 4 KiB MemTable target |
| `MEMTABLE_MAX_ENTRIES` | 64 | fixed guest MemTable slots |
| `SSTABLE_BLOCK_SIZE` | 1024 | immutable 1 KiB data blocks |
| `BLOOM_BYTES` / `BLOOM_HASHES` | 32 / 3 | compact 256-bit Bloom filter |
| `MAX_SSTABLE_BYTES` | 65536 | 64K-class file cap |
| `COMPACTION_TRIGGER` | 4 | compact when SSTables exceed four |
| `MAX_WAL_BYTES` | 65536 | bounded WAL recovery input |

The original A2-2177 backlog sketch also mentioned a future Go differential
oracle and a guest implementation; A2-2419 supplies the Go oracle, while
the guest implementation remains out of scope. `tools/a2lsm.py` is the
deterministic Python reference for HOST work.

## 2. File formats

All multi-byte integers are little-endian. A store directory contains only
`wal.log`, immutable `sst-NNNNNNNN.sst` files, and transient `*.tmp` files.
On open any `*.tmp` is unlinked (an interrupted flush/compaction temp), then
SSTables and the WAL are validated.

### WAL (`wal.log`)

Sequential records appended in operation order; no file header. Each record:

| Bytes | Field | Rule |
|---:|---|---|
| 4 | `seq` | uint32, segment starts at `1` and increments by 1 |
| 1 | `op` | `1` = PUT, `2` = DEL |
| 1 | `key_len` | `1..32` |
| 2 | `value_len` | `0..128`; must be `0` for DEL |
| `key_len` | key | raw bytes |
| `value_len` | value | raw bytes (empty for DEL) |
| 4 | CRC32 | IEEE CRC32 (`zlib.crc32`) over all preceding record bytes |

A record frame is `12 + key_len + value_len` bytes (max 172). CRC32 is
error detection only, not cryptography. Recovery decodes the longest valid
prefix: the first truncated header/body, bad operation/length field, or CRC
mismatch marks a torn/corrupt tail. A non-empty discarded tail is trimmed by
a temp-file write + rename; a zero-length prefix unlinks `wal.log`. A valid
CRC with non-contiguous sequence numbers is treated as corruption
(`LsmError`), not a torn tail. Every acknowledged `put`/`delete` has already
appended and synced its WAL frame; recovery applies valid records to the
MemTable without auto-flushing.

### SSTable (`sst-NNNNNNNN.sst`)

An immutable sorted unique-key table, generation `NNNNNNNN` (8 decimal
digits, starting at `1`). Layout:

1. **Header (24 bytes):** `<6sBBHIIHI>`
   - `magic = "A2SST1"` (6 bytes), `version = 1`, reserved byte `0`;
   - `block_size = 1024` (uint16), `entry_count` (uint32);
   - `data_blocks` (uint32), `bloom_bytes = 32` (uint16), reserved `0`
     (uint32).
2. **Data blocks:** `data_blocks * 1024` bytes. Entries are sorted strictly
   increasing by key and packed greedily without crossing a 1 KiB boundary;
   the remainder of each block is zero padding. Each entry is:
   `op` (1: PUT, 2: DEL), `key_len` (1), `value_len` (uint16), key bytes,
   value bytes (empty for DEL). The file must use the canonical greedy
   packing; no empty trailing blocks are permitted.
3. **Bloom filter (32 bytes = 256 bits):** three hash positions per key
   using FNV-1a (`basis 0x811c9dc5` and `0x9e3779b9`) double hashing:
   `bit = (h1 + i*h2) mod 256`, bit `n` stored at byte `n//8`, bit `n%8`.
   Keys include tombstones. A false query result means definitely absent;
   true means maybe present.

Total size is `24 + data_blocks*1024 + 32 <= 65536` bytes. `decode_sstable`
is canonical and strict: it rejects bad header fields, length mismatch,
invalid entries, entries crossing blocks, nonzero padding, unsorted/duplicate
keys, entry-count mismatch, a Bloom mismatch, or any bytes that differ from
the canonical encoder output.

### Flush, compaction, and crash points

- **Flush:** sort MemTable entries into a new `sst-NNNNNNNN.sst`: write
  `sst-...tmp`, atomic rename to final, then unlink `wal.log`, then reset
  MemTable and WAL sequence. A crash before rename leaves the WAL intact;
  a crash after rename before unlink leaves both the SSTable and WAL (replay
  is idempotent); a crash after unlink keeps the SSTable. Stale `.tmp` is
  ignored/removed on open.
- **2-way compaction:** when more than four SSTables exist, merge the two
  newest generations (higher generation wins per key) into a new highest
  generation through `sst-new.tmp` → rename, then unlink both inputs. A
  crash before rename keeps the inputs; after rename both new and old files
  are present and newest-generation precedence yields the same logical
  state; after unlinking inputs only the merged table remains. This
  reference retains tombstones (no tombstone GC); correctness does not
  depend on dropping them.
- SSTables are validated on open, so malformed committed files fail closed
  with `LsmError`; unknown non-store files in the directory are ignored.

## 3. Host reference API, CLI, and tests

`tools/a2lsm.py` is stdlib-only (no sockets, no third-party packages) and
exports `LsmError`, `Entry`, `WalRecord`, `MemoryFS`, `DiskFS`, `LsmStore`,
`encode_wal_record`, `decode_wal_records`, `bloom_filter`, `bloom_maybe`,
`encode_sstable`, `decode_sstable`, and the format limit constants. `LsmStore`
accepts `MemoryFS` (deterministic in-memory snapshots for crash tests) or
`DiskFS` (real directory with fsync + `os.replace`); `LsmStore.open(dir)`
is the disk convenience constructor.

```sh
python3 -I -B tools/a2lsm.py --dir DIR put KEY VALUE
python3 -I -B tools/a2lsm.py --dir DIR get KEY      # raw value bytes; 1 if absent
python3 -I -B tools/a2lsm.py --dir DIR del KEY
python3 -I -B tools/a2lsm.py --dir DIR scan [START [END]]  # hex key<TAB>hex value
python3 -I -B tools/a2lsm.py --dir DIR stats       # deterministic JSON
```

CLI text arguments are UTF-8 encoded to bytes; `get` writes raw value bytes
with no added newline and exits `1` on not-found; invalid input/store errors
print `a2lsm: <message>` to stderr and exit `2`; success exits `0`. `scan`
uses two hex columns so binary keys/values remain unambiguous.

`tools/test-a2lsm.py` (wired into `scripts/test-host-scripts.sh` and, since
A2-2419, `scripts/test-trunk-ci.sh --host-only`) covers exact WAL and
SSTable layouts, round-trips and strict corruption rejection, Bloom
membership/no-false-negatives, put/get/delete/scan bounds and validation,
clean and torn/corrupt WAL recovery at every truncation point, MemTable
flush limits, 2-way compaction/tombstone precedence, stale temp cleanup,
deterministic power-loss snapshot replay across every flush and compaction
filesystem mutation, DiskFS + CLI behavior, and stdlib-only imports.

A2-2475 hardening: WAL recovery validates that a valid recovered MemTable
can fit one canonical SSTable before any torn-tail trim, so an oversized
crafted WAL fails closed on open rather than yielding an unwritable store;
CLI non-UTF-8 arguments raise a domain error with a stable JSON/text error.
`tools/test-fun-demo-host-regressions.py` covers these edges and is wired
into `scripts/test-host-scripts.sh` and `scripts/test-trunk-ci.sh --host-only`.

### Go differential oracle (A2-2419)

`internal/a2lsm` is an independent stdlib-only Go implementation of the same
bounded format and engine; `cmd/a2lsm-oracle` mirrors the Python CLI
(`--dir DIR [--json] put|get|del|scan|stats`, raw value bytes for plain
`get`, deterministic compact JSON, exit `1` on not-found, `2` on domain
error). The package exports `LsmError`, `Entry`, `WalRecord`, `MemoryFS`,
`DiskFS`, `Store` (`NewStore`, `OpenStore`), `EncodeWalRecord`,
`DecodeWalRecords`, `BloomFilter`, `BloomMaybe`, `EncodeSSTable`,
`DecodeSSTable`, and the same format limit constants.

```sh
go run ./cmd/a2lsm-oracle --dir DIR put KEY VALUE
go run ./cmd/a2lsm-oracle --dir DIR --json get KEY
go test -count=1 ./internal/a2lsm ./cmd/a2lsm-oracle
```

`internal/a2lsm/a2lsm_test.go` executes the Python reference
(`tools/a2lsm.py`) as a mandatory independent oracle (absence of `python3`
fails rather than skips) and compares canonical JSON results: exact WAL and
SSTable bytes and cross-decoding, Bloom bits/queries, composed operation
plans (including error plans, entry/byte auto-flush, multi-block SSTables
and compaction generations), recovery over a truncation sweep plus CRC,
header, sequence, size, Bloom, magic and generation corruption, cross-open
of Go/Python stores, and per-step CLI stdout/stderr/exit/store-file parity.
The host gate runs both the Python reference suite and the Go differential
suite with no sockets, devices, MAME boots, or firmware/guest bytes.

## Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** no `a2lsm` code/design existed on main; this delta adds
  a deterministic stdlib-only LSM KV reference with sequential CRC32 WAL,
  4 KiB/64-entry MemTable, canonical 1 KiB-block SSTables with 32-byte Bloom
  filter, 2-way newest compaction via temp + atomic rename/unlink, and
  put/get/delete/scan plus crash-recovery tests, wired into host-scripts.
- **Tested:** codec exact bytes and strict decoders; WAL torn-tail and CRC
  truncation sweep; snapshot replay at every filesystem mutation during
  flush, automatic flush, and compaction; tombstone/compaction precedence;
  limits and validation; DiskFS/CLI exit contracts; tmp-guards and
  diff-check (see `reports/agent-8/A2-2177.md`).
- **Trusted:** host Python is the reference model; `MemoryFS` snapshots
  model crash states deterministically and `DiskFS` uses host fsync/rename,
  but no real power-loss filesystem fault injection, guest 65C02 build,
  MAME/emulator run, or hardware card was exercised. CRC32 is not
  authentication.
- **Out of scope:** guest C/ASM implementation and 12–16 KiB fit, Wozix VFS
  integration, directory fsync/rename edge cases beyond host filesystems,
  tombstone GC/full compaction, multi-level/leveled compaction, caching,
  concurrency/locking, range-delete/prefix operations, encryption/auth,
  and any app/guest/ABI changes (A2-2419 Go oracle is HOST-only).
