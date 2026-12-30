# a2tnfs — host TNFS client (FujiNet tnfsd)

Pure-host TNFS (tnfsd protocol) client codec + minimal client in
`tools/a2tnfs.py` (landed A2-2068/A2-2112; gap-fill A2-2142). It never
boots a guest and never touches hardware. Conventional tnfsd port is
16345/UDP. The minimal strict socket-free facade and 17-test oracle added
by A2-2170 are in
[architecture/a2-tnfs.md](architecture/a2-tnfs.md) (`tools/a2_tnfs.py`,
`tools/test-a2_tnfs.py`).

## A2-2301 hardening: deterministic `--json`, bounded I/O, fail-closed validation

The legacy UDP client now has a strict machine-readable contract while
preserving the plain `ls`/`cat`/`put`/`stat` output and the existing wire
table above:

- `--json` (accepted before or after the subcommand) emits exactly one
deterministic, key-sorted, compact JSON object on stdout (schema
`a2tnfs-result-v1`), with no elapsed-time/timing fields. Success objects
carry `schema`, `ok:true`, `status:"ok"`, `op`, `host`, `port`, `timeout`,
`retries`, `server`, `mountpoint` and operation fields: `ls` adds `path`,
`count`, `entries` (`name`, `type` `"file"`/`"dir"`, `size`, sorted by
name); `cat` adds `path`, `bytes`, `data_hex`; `stat` adds `path`, `mode`,
`mode_hex`, `size`, `is_dir`; `put` adds `path`, `local`, `bytes`, `chunks`.
- Validation/usage failures under `--json` (including argparse errors) emit
one object with `schema`, `ok:false`, `status:"invalid"`, `error` and exit
2, plus `a2tnfs: <message>` on stderr; no datagram is sent. Runtime failures
use `status:"tnfs_error"` (exit 1, with `error_code`, `error_name`, `cmd`),
`status:"network_error"` (exit 3) or `status:"codec_error"` (exit 3, exit
codes otherwise unchanged). Plain-mode errors write only `a2tnfs: ...` to
stderr.
- Bounded fail-closed validation occurs before any socket or mount:
`--timeout` must be finite and `0 < timeout <= MAX_TIMEOUT` (60 s),
`--retries` must be `0..MAX_RETRIES` (20), `--port` is `1..65535`,
`--host` is a non-empty hostname/address without whitespace/control bytes,
`--server` is at most 255 UTF-8 bytes without NUL, and every path/mountpoint
must be absolute, at most 255 UTF-8 bytes, without NUL or `..` segments.
`put` reads its local file/stdin before mounting, so missing/unreadable
input fails with exit 2 without touching the network. Library constructors
and path methods enforce the same guards (`TnfsConfigError`); packet
requests/responses over `MAX_PACKET` (4096) fail closed locally.
- Session cleanup is best-effort UMOUNT plus socket close on operation
errors; a short WRITE count fails closed as a network error. Retries resend
the identical packet/seq (WRITE replay-safe), stale/wrong-cmd replies are
ignored, and truncated/oversized replies fail closed immediately.
- Tests: `scripts/test-a2tnfs.py` is the comprehensive loopback/mock suite
(fake tnfsd on 127.0.0.1, JSON determinism/schema, every CLI validation
path, bounded timeout/retry exhaustion, dropped/stale/malformed/oversize/
short-write faults, session cleanup and wiring hygiene) wired into
`scripts/test-trunk-ci.sh --host-only`; `tools/test-fujinet-tnfsd-host.py`
adds A2-2330 aggregate cap/codec/loopback/modern-client hardening tests
(also host-only wired), and the original 24-test `tools/test-a2tnfs.py`
remains in `tools/Makefile test` with `scripts/test-a2tnfs.sh` running both.
All suites are pure HOST (0 guest/kernel/SDK bytes, 0 MAME boots, 0 Docker,
no external network/hardware).

## A2-2330 hardening: bounded aggregate file/directory operations

- `MAX_FILE_BYTES = 1 MiB`: `put` reads its local file/stdin with a bounded
`MAX_FILE_BYTES + 1` probe before mounting; larger input fails closed with
JSON `status:"invalid"` / exit 2 and sends no datagram. `TnfsFile.read_all`
accepts `max_bytes=MAX_FILE_BYTES` (bounded 1..MAX_FILE_BYTES) and refuses
oversized reads with `CodecError`; CLI `cat` uses the default and emits no
partial output. `TnfsFile.write` rejects non-bytes-like data with
`CodecError`, and `encode_request` rejects bool/non-int seq/cmd and
non-bytes-like payloads.
- `MAX_DIR_ENTRIES = 4096`: `TnfsDir.readdir_all(count=0xFF,
max_entries=MAX_DIR_ENTRIES)` and `TnfsClient.listdir(..., max_entries=...)`
fail closed with `CodecError` if full READDIR batches keep exceeding the
cap, so a hostile/repeating server cannot loop forever; CLI `ls` uses the
default cap and still unmounts on codec errors.
- `tools/test-fujinet-tnfsd-host.py` adds bounded HOST tests for these
limits, wire framing, loopback mock server commands, JSON status/errors,
and modern `a2_tnfs_client.py` hardening; it is wired into
`scripts/test-trunk-ci.sh --host-only` alongside `scripts/test-a2tnfs.py`.

## Use

```
python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 ls /MNT
python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 cat /MNT/HELLO.TXT
python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 put local.bin /MNT/X.BIN
python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 --retries 5 stat /MNT
```

Library: `TnfsClient.mount/open/read/read_all/write/seek/tell/listdir/stat`
plus `TnfsDir.readdir/readdir_all` and `TnfsClient` used as a context
manager. Exit codes: 0 ok, 1 server error, 2 usage, 3 network/malformed.

## Wire format

Request `[seq u8][cmd u8][payload...]`; response
`[seq u8][cmd|0x80 u8][err i8][payload...]`, `err == 0` is success.
Commands: MOUNT 0x00, OPEN 0x01, CLOSE 0x02, READ 0x03, WRITE 0x04,
LSEEK 0x05, TELL 0x06, OPENDIR 0x07, READDIR 0x08, CLOSEDIR 0x09,
STAT 0x10, UMOUNT 0x11. Full payload table is in the `a2tnfs.py`
module docstring.

Loss handling: a timeout resends the identical packet (same seq) up
to `--retries` times; a seq-aware server replays its cached response
so a resent WRITE is not applied twice. Stale-seq replies are ignored.
Chunks that would exceed `MAX_PACKET` (4096) fail closed locally with
`CodecError` (`MAX_WRITE`, `MAX_READ`) instead of truncating silently.
`readdir_all` pages READDIR until a short/empty batch.

## Tests

`python3 tools/test-a2tnfs.py` (also in `make -C tools test`): codec
unit tests plus loopback client tests against an in-process fake
tnfsd on 127.0.0.1 (dict filesystem, dropped-response and stale-seq
fault injection, READDIR paging). No external network.

## Trusted / unverified

Interop with a real FujiNet tnfsd is **Trusted**, not proven here:
the fake server implements the same documented wire format, so a
divergence between that format and a live tnfsd (field order, error
codes, READDIR paging semantics, `STAT` mode bits for `is_dir`) would
not be caught by these tests. First live-server check should be
`ls`/`cat`/`put`/`stat` against a real tnfsd on loopback/LAN.
