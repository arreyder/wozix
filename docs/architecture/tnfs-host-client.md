# Host-side FujiNet TNFS 1.3 client (A2-2210, extended A2-2245/A2-2276/A2-2330/A2-2334/A2-2387/A2-2453)

Status: **HOST client, CLI, tests and design only**. No guest, kernel, SDK,
VFS, syscall, ABI, card, firmware, MAME, Docker or hardware change.
The host tool is `tools/a2_tnfs_client.py`, with a host-only test suite
`tools/test-a2_tnfs_client.py` (23 tests) wired into
`scripts/test-host-scripts.sh` and `scripts/test-trunk-ci.sh --host-only`.
It talks loopback UDP to either the in-process `TnfsOracleServer` fake or
the real pinned `toolchains/.install/bin/tnfsd` started by the test.
A2-2245 adds the deterministic `write` command, local fail-closed wire-path
validation, malformed-response/timeout/path-traversal negatives, writable
real-`tnfsd` loopback coverage, and host-only trunk CI gating.
A2-2276 adds `checksum` (SHA-256/CRC32 with optional expected digests),
an explicit `umount` lifecycle probe, a `readdir` alias for `dir`, and an
explicit `--json` compatibility flag; the already-wired suite grows to 21
tests including fake, scripted and real-`tnfsd` coverage for those surfaces.
A2-2334 adds strict TNFS `LSEEK` (0x25) codec/server/client support and the
`lseek PATH --offset N [--whence set|cur|end]` CLI command, plus the bounded
pure-HOST protocol-operation suite `tools/test-tnfs-protocol-ops.py` covering
MOUNT/UMOUNT, OPEN/READ/WRITE/LSEEK/CLOSE, STAT, OPENDIR/READDIR/CLOSEDIR,
status/error paths, malformed requests/replies and bounded timeout/retry
delivery.

A2-2330 hardens the host bounds around the existing surfaces:
`validate_host` local `--host` validation (non-empty, <=253 chars, no whitespace/control) before
any socket; `TnfsOracleClient` validates host and finite timeout `(0, 60]`
and caps `read_all` at `MAX_READ_BYTES = 1 MiB`, directory listings at
`MAX_DIR_ENTRIES = 4096` / `MAX_DIR_PAGES = 256`; `dir --opendirx` validates
`--wildcard` locally before MOUNT; READ replies larger than the requested
`--chunk` fail closed as codec errors; and `write` bounds `--input`,
`--data`, and `--data-hex` payloads at `MAX_WRITE_BYTES = 1 MiB` before any
socket opens. `tools/test-fujinet-tnfsd-host.py` is a new pure-HOST suite
for these bounds and legacy/mock protocol paths, wired into
`scripts/test-trunk-ci.sh --host-only`.

A2-2453 fills the Go host-client protocol test gap without adding a second
wire implementation: `internal/tnfs/client_protocol_test.go` drives
`internal/tnfs.Client` against an in-process scripted UDP responder and pins
MOUNT/UMOUNT/OPEN/READ/CLOSE/OPENDIR/READDIR/CLOSEDIR wire bytes, session-id
and sequence filtering, retry identity/exhaustion, status errors and
short/truncated reply cleanup. The same coverage made `internal/tnfs/client.go`
reject wrong-session replies and short OPEN/OPENDIR/READDIR payloads instead
of panicking or looping. `internal/fujinet/fujinet_protocol_test.go` adds
`httptest` protocol tests for host-slot bounds/response validation, mount
read/write query modes and escaping, eject, firmware `<li>` error-page parsing,
HTTP status, canceled context and transport errors. Both Go packages are now
run by `scripts/test-host-scripts.sh` and `scripts/test-trunk-ci.sh --host-only`.

## 1. Trunk-first relation to existing TNFS work

Main `dde37160` already carried several complementary TNFS pieces; this
task did not duplicate or rewrite them:

- `tools/a2tnfs.py` + `tools/test-a2tnfs.py` + `docs/a2tnfs.md`: legacy
  single-envelope UDP client, mock server, `ls`/`cat`/`put`/`stat` CLI
  (A2-2068/2112/2142).
- `tools/a2_tnfs.py` + `tools/test-a2_tnfs.py` + `docs/architecture/a2-tnfs.md`:
  minimal **socket-free** strict reference for a subset of old-style
  messages (A2-2170); deliberately has no UDP transport or real-tnfsd
  interop.
- `tools/a2_tnfs_oracle.py` + `tools/test-a2_tnfs_oracle.py` +
  `tests/protocol/tnfs-oracle-vectors.json` +
  `docs/architecture/wozix-tnfs-client.md`: strict modern TNFS 1.3 wire
  codec, in-memory fake server, deterministic vectors, and reference
  `TnfsOracleClient` (A2-2186). That module is the authoritative codec
  and loopback server, but its CLI only does `--self-test`/`--demo`/
  `--decode-*`; it exposes no mount/open/read/dir/stat host command and
  its tests never start the real `tnfsd`.
- `internal/tnfs` (Go) and `scripts/tnfs.sh` / `make tnfs-test`: separate
  Go TNFS client flow and publish/check path; untouched here.

A2-2210 adds only the missing host-client surface and real-server proof:

| File | Change |
|---|---|
| `tools/a2_tnfs_client.py` | New stdlib-only host client CLI/library wrapping the strict A2-2186 codec/client via `importlib` (works under `python3 -I`), one-shot `mount`/`open`/`read`/`dir`/`stat` commands, deterministic JSON output, explicit exit codes. |
| `tools/test-a2_tnfs_client.py` | New host suite: deterministic in-process fake-server tests for every command/option/error/cleanup path, plus real local pinned `tnfsd` loopback interop tests. |
| `docs/architecture/tnfs-host-client.md` | This design note. |
| `scripts/test-host-scripts.sh` | Wire `tools/test-a2_tnfs_client.py` after the A2-2186 oracle suite. |

`tools/a2_tnfs_oracle.py`, its vectors/tests, codecs, guest docs and any
kernel/guest files are unchanged.

A2-2245 extends the existing host client and tests instead of adding a
second TNFS implementation:

| File | A2-2245 change |
|---|---|
| `tools/a2_tnfs_client.py` | Add `write` (`--data`/`--data-hex`/`--input`, chunked WRITE, default `O_WRONLY+O_CREAT+O_TRUNC`, `--flags`/`--mode`/`--chunk`, schema `a2-tnfs-client-write-v1`); validate every wire path and `--mountpoint` locally (absolute, no NUL, no `..`, <=255 UTF-8 bytes) before opening a socket/session; keep imports stdlib-only and delegate all wire I/O to the canonical oracle. |
| `tools/test-a2_tnfs_client.py` | Add write/append/truncate/exclusive/read-only/missing/dir tests, path-traversal/relative/NUL/oversize guards, scripted loopback malformed/stale/dropped-datagram negative tests, raw strict-framing no-mutation tests, and writable real-`tnfsd` loopback write/path coverage. |
| `scripts/test-trunk-ci.sh` | Gate `tools/test-a2_tnfs_client.py` and the strict `tools/test-a2_tnfs_oracle.py` protocol suite in `--host-only`. |
| `docs/architecture/tnfs-host-client.md` | Document the A2-2245 write/path/negative extensions and updated evidence boundary. |

A2-2276 extends the same canonical client rather than adding a second TNFS
implementation:

| File | A2-2276 change |
|---|---|
| `tools/a2_tnfs_client.py` | Add `checksum` (`--chunk`/`--max-bytes`/`--expect-sha256`/`--expect-crc32`, schema `a2-tnfs-client-checksum-v1`); add explicit `umount` MOUNT/UMOUNT lifecycle probe (schema `a2-tnfs-client-umount-v1`); add `readdir` alias for `dir`; accept global `--json` explicitly (output was already deterministic JSON); share one `_read_file` loop between `read` and `checksum`; use stdlib `hashlib`/`zlib` for digests. |
| `tools/test-a2_tnfs_client.py` | Add checksum expected/actual/mismatch/local-limit/server-error tests, `umount` status-error/malformed-reply scripted lifecycle tests, `readdir` alias and explicit `--json` byte-identity tests, real-`tnfsd` checksum/`umount`/`readdir`/`--json` interop tests; allow stdlib `hashlib`/`zlib` in the AST hygiene allowlist; 17 → 21 tests. |
| `docs/architecture/tnfs-host-client.md` | Document the A2-2276 commands, exit codes and test evidence. |

`tools/a2_tnfs_oracle.py`, its vectors/tests, guest code, and the already
present trunk-CI/host-script wiring are unchanged by A2-2276.

A2-2334 extends the same canonical codec/client rather than adding another
wire implementation:

| File | A2-2334 change |
|---|---|
| `tools/a2_tnfs_oracle.py` | Add `CMD_LSEEK=0x25` (`COMMAND_NAMES`, `LSEEK`): strict 6-byte payload `fd u8`, `whence u8` (`SEEK_SET=0`/`SEEK_CUR=1`/`SEEK_END=2`), signed `offset i32le`; 4-byte `position u32le` reply; server enforcement of open fd, signed offset/position bounds and `EBADFD`/`EINVAL` statuses; `TnfsOracleClient.lseek(fd, offset, whence)`. |
| `tools/a2_tnfs_client.py` | Add one-shot `lseek PATH --offset N [--whence set|cur|end]` (`OPEN O_RDONLY`, `LSEEK`, `CLOSE`, `UMOUNT`; schema `a2-tnfs-client-lseek-v1`, local offset range validation, exit 1/2/3 taxonomy unchanged). |
| `tools/test-tnfs-protocol-ops.py` | New focused bounded pure-HOST protocol suite: direct fake-server codec/operation/error matrix plus loopback client lifecycle and scripted socket stale/malformed/timeout/retry tests. |
| `tools/test-a2_tnfs_client.py`, `tools/test-a2_tnfs_oracle.py` | Add fake CLI/real-`tnfsd` LSEEK + closedir lifecycle tests and pin `CMD_LSEEK`/`SEEK_*` constants. |
| `scripts/test-trunk-ci.sh`, `scripts/test-host-scripts.sh` | Run `tools/test-tnfs-protocol-ops.py` in the host-only trunk gate and host-scripts gate. |
| `docs/architecture/tnfs-host-client.md`, `docs/architecture/wozix-tnfs-client.md` | Document LSEEK wire format/CLI and the new bounded protocol-operation suite. |

## 2. Client design

`tools/a2_tnfs_client.py` is a thin, host-only wrapper over
`TnfsOracleClient` and the strict TNFS 1.3 wire codec from
`tools/a2_tnfs_oracle.py`:

```
host CLI / tests
      |
      v
a2_tnfs_client.connected(args)
      |  TnfsOracleClient(host, port, timeout, retries)
      |  MOUNT request -> session id, server version, retry_ms
      |  operation (stat/open/read/checksum/write/lseek/dir/readdir/umount)
      |  UMOUNT in finally; socket always closed
      v
UDP 127.0.0.1:<ephemeral>  or  real tnfsd -b 127.0.0.1 -p <port> <root>
                               (temporary loopback root; no -r for write tests)
```

- **One-shot session per invocation.** Each command mounts, performs its
  operation, unmounts and closes the socket even on status, codec or
  transport errors. There is no background connection, listener, daemon,
  or persistent socket.
- **Defaults and safety.** Host defaults to `127.0.0.1` and port to
  `16384` (from the oracle constants). The client can talk to a named LAN
  FujiNet/tnfsd host when `--host` is supplied explicitly; all tests bind
  and contact loopback only. No credential files, environment dumps, card
  I/O, `/dev/tty*` or hardware access.
- **Reused strict wire behavior.** MOUNT session IDs, little-endian
  envelope, sequence/retry handling, EAGAIN backoff, error status names,
  OPEN flags, READ chunk bounds (1..512), STAT field decoding, OPENDIR/
  READDIR EOF handling and OPENDIRX/READDIRX sorting/filtering all come
  from the A2-2186 codec/client rather than a second implementation.
- **Local limits before/after wire.** `--host`, `--chunk`, `--max-bytes`,
  `--flags`, `--mode`, `--diropt`, `--dirsort`, `--max-results`,
  `--batch`, `--timeout`, `--retries`, `--port`, `--version` and `--wildcard`
  are validated fail-closed; wire paths and `--mountpoint` must be absolute,
  contain no NUL or `..`, and fit 255 UTF-8 bytes. READ replies larger than
  `--chunk` and write payloads above `MAX_WRITE_BYTES` (1 MiB) are refused,
  and the oracle client bounds `read_all`/directory listings. Codec/usage/
  local errors exit 2.

### Commands and JSON results

Global options come before the subcommand:
`--host`, `--port`, `--timeout`, `--retries`, `--mountpoint`, `--user`,
`--password`, `--version` (`MAJOR.MINOR`, default `1.3`), `--json`
(output is always deterministic JSON; the flag is accepted explicitly so
scripts can request it without changing behavior).

| Command | Wire operations | JSON schema / key fields |
|---|---|---|
| `mount` | `MOUNT`, `UMOUNT` | `a2-tnfs-client-mount-v1`: `host`, `port`, `mountpoint`, `session`, `version` `[major, minor]`, `retry_ms`, `umounted: true` |
| `umount` | `MOUNT`, `UMOUNT` | `a2-tnfs-client-umount-v1`: `host`, `port`, `mountpoint`, `session`, `umounted: true` |
| `stat PATH` | `MOUNT`, `STAT`, `UMOUNT` | `a2-tnfs-client-stat-v1`: `path`, `stat` `{mode, mode_octal, uid, gid, size, atime, mtime, ctime, is_dir, is_file}` |
| `lseek PATH --offset N [--whence set|cur|end]` | `MOUNT`, `OPEN O_RDONLY`, `LSEEK` (`fd u8`, `whence u8`, `offset i32le`), `CLOSE`, `UMOUNT` | `a2-tnfs-client-lseek-v1`: `path`, `offset` (signed 32-bit), `whence` (`set`/`cur`/`end`), `position` (u32le returned by server) |
| `open PATH [--flags N] [--mode OCTAL]` | `MOUNT`, `OPEN`, `STAT`, `CLOSE`, `UMOUNT` | `a2-tnfs-client-open-v1`: `path`, `fd`, `flags`, `mode`, `mode_octal`, `stat` |
| `read PATH [--chunk N] [--max-bytes N] [--output FILE]` | `MOUNT`, `OPEN O_RDONLY`, `READ` loop to EOF/512, `CLOSE`, `UMOUNT` | `a2-tnfs-client-read-v1`: `path`, `bytes`, `output` (or `null`), `data_hex` (hex, or `null` when `--output` writes raw bytes) |
| `checksum PATH [--chunk N] [--max-bytes N] [--expect-sha256 HEX] [--expect-crc32 HEX]` | `MOUNT`, `OPEN O_RDONLY`, `READ` loop to EOF/512, `CLOSE`, `UMOUNT` | `a2-tnfs-client-checksum-v1`: `path`, `bytes`, `chunks`, `sha256`, `crc32`, `expected_sha256`, `expected_crc32`, `verified` |
| `write PATH (--data TEXT / --data-hex HEX / --input FILE) [--flags N] [--mode OCTAL] [--chunk N]` | `MOUNT`, `OPEN` (default `O_WRONLY+O_CREAT+O_TRUNC`), chunked `WRITE`, `CLOSE`, `STAT`, `UMOUNT` | `a2-tnfs-client-write-v1`: `path`, `flags`, `mode`, `mode_octal`, `bytes`, `chunks`, `written`, `stat` |
| `dir PATH` (alias `readdir`) | `MOUNT`, `OPENDIR`, `READDIR` loop, `CLOSEDIR`, `UMOUNT` | `a2-tnfs-client-dir-v1`: `path`, `opendirx: false`, `total`, `count`, `entries: [{name}]` |
| `dir PATH --opendirx ...` (alias `readdir`) | `MOUNT`, `OPENDIRX`, `READDIRX` loop, `CLOSEDIR`, `UMOUNT` | `a2-tnfs-client-dir-v1`: `path`, `opendirx: true`, `total`, `count`, `entries: [{name, flags, size, mtime, ctime}]` |
| `mkdir PATH` | `MOUNT`, `MKDIR`, `STAT`, `UMOUNT` | `a2-tnfs-client-mkdir-v1`: `path`, `stat` |
| `rmdir PATH` | `MOUNT`, `RMDIR`, `UMOUNT` | `a2-tnfs-client-rmdir-v1`: `path` |
| `unlink PATH` | `MOUNT`, `UNLINK`, `UMOUNT` | `a2-tnfs-client-unlink-v1`: `path` |
| `chmod PATH --mode OCTAL` | `MOUNT`, `CHMOD`, `STAT`, `UMOUNT` | `a2-tnfs-client-chmod-v1`: `path`, `mode`, `mode_octal`, `stat` |
| `rename OLD NEW` | `MOUNT`, `RENAME`, `STAT`, `UMOUNT` | `a2-tnfs-client-rename-v1`: `old_path`, `new_path`, `stat` |
| `size` | `MOUNT`, `SIZE`, `SIZEBYTES`, `UMOUNT` | `a2-tnfs-client-size-v1`: `total_kib`, `total_bytes` |
| `free` | `MOUNT`, `FREE`, `FREEBYTES`, `UMOUNT` | `a2-tnfs-client-free-v1`: `free_kib`, `free_bytes` |

`TELLDIR` (0x15) is library-only (`TnfsOracleClient.telldir(handle)`):
a one-shot CLI session cannot carry a dir handle across invocations. The
oracle returns its cursor index; real `tnfsd` returns an opaque
`telldir()` cookie, so values are not portable across implementations.
`SIZE`/`FREE` (0x30/0x31) return KiB u32 replies; `SIZEBYTES`/`FREEBYTES`
(0x32/0x33) return byte-exact u64 replies against the in-memory FS
capacity (`TnfsInMemoryFs.capacity_bytes`, default 64 MiB).

`dir --opendirx` accepts `--diropt`, `--dirsort`, `--max-results`,
`--wildcard` and `--batch`; supplying any of those without `--opendirx`
is a usage error (exit 2). `read --max-bytes` defaults to 1 MiB and fails
with exit 2 before returning oversized data; `--output` writes raw bytes
and omits `data_hex` so binary payloads never have to appear in logs.

`umount` is the explicit one-shot MOUNT/UMOUNT lifecycle probe; it reports
the session id and `umounted: true` after UMOUNT succeeds (a UMOUNT status
or transport failure is surfaced as exit 1 or 3). `readdir` is an exact
alias for `dir` (same wire paths, options and JSON schema). `checksum`
reads the file through the same bounded READ loop as `read`, computes
SHA-256 and CRC32 (`zlib`, 8 lowercase hex digits), and reports the number
of non-empty READ replies in `chunks`. `--expect-sha256` (64 hex chars)
and `--expect-crc32` (8 hex chars) are validated locally before connecting,
normalized to lowercase, reported as `expected_*`, and set `verified: true`
when at least one expectation was supplied; any mismatch fails closed with
exit 1 and stderr `checksum mismatch ...` (no JSON on stdout).

`lseek` opens a readable path, applies a single TNFS `LSEEK` (0x25) with a
signed 32-bit `--offset` and `--whence` (`set`=0, `cur`=1, `end`=2), then
closes the fd and reports the server-returned position. `--offset` is
validated locally to `-2147483648..2147483647`; an invalid `--whence`,
missing/overflowing offset or bad path is exit 2 before connecting, and a
server `EBADFD`/`EINVAL` status is exit 1. `lseek` is a one-shot CLI probe;
`TnfsOracleClient.lseek(fd, offset, whence)` is the reusable library helper.

`write` requires exactly one payload source: `--data` (UTF-8 text),
`--data-hex` (raw bytes), or `--input FILE` (raw file bytes, read before
any socket opens). It defaults to `O_WRONLY|O_CREAT|O_TRUNC` (create or
truncate), mode `0644`, and 512-byte chunks; `--flags` accepts any
writable allowed combination (for example `0x30a` = `O_WRONLY|O_CREAT|
O_APPEND`), `--mode` is octal `0..07777`, and every chunk's written count
must match exactly. Local validation refuses `O_RDONLY`, unsupported
flag bits, bad modes/chunks, invalid hex, unreadable `--input`, and empty
or multiple payload sources with exit 2 before any session is opened.

Every wire path (`stat`/`open`/`read`/`checksum`/`write`/`lseek`/`dir`/`readdir`)
and `--mountpoint` is validated locally before connecting: it must start
with `/`, contain no NUL or `..`, and encode to at most 255 UTF-8 bytes.
Traversal or malformed paths fail closed with exit 2 and leak no session;
ordinary dot-names such as `.HIDDEN` remain usable.

### Exit codes and errors

| Code | Meaning |
|---:|---|
| 0 | success; exactly one JSON object on stdout, nothing on stderr |
| 1 | TNFS status error (`ENOENT`, `EACCES`, `EPROTO`, `EISDIR`, ...), stderr `a2-tnfs-client: <NAME> (0xNN) on <CMD>`; or `checksum` mismatch with `--expect-sha256`/`--expect-crc32` (`checksum mismatch ...`) |
| 2 | usage, codec, local validation (`--version`, limit exceeded, bad option, bad `--expect-*` digest) or output-write error |
| 3 | UDP transport/network error after configured retries |

## 3. Test design (SKIP != PASS)

`tools/test-a2_tnfs_client.py` uses pure host stdlib and loopback UDP:

0. **A2-2330 hardening suite:** `tools/test-fujinet-tnfsd-host.py` covers
   legacy `a2tnfs.py` wire/aggregate caps and loopback mock commands/JSON
   errors, modern client oracle/CLI host, wildcard, write-cap and READ-reply
   bound refusals before/after wire, and source/gate/docs wiring.
1. **In-process fake server:** starts `TnfsOracleServer` on ephemeral
   `127.0.0.1`; exercises `mount`, `umount`, `stat`, `open`, `read` (small,
   chunked, empty, binary safe, `--output`, `--max-bytes`), `checksum`
   (small, chunked, empty, binary, expected SHA-256/CRC32 match, uppercase
   normalization, individual expectations, mismatch exit 1, bad digest
   syntax, max-bytes/status errors), `write` (create/truncate, `--data-hex`
   binary, `--input`, empty, chunked, append, exclusive create,
   read-only/missing/dir errors), plain `dir` and `readdir` alias,
   `--opendirx` with wildcard/batch/max-results, explicit `--json`
   byte-identity, credentials/mountpoint/protocol-version options,
   path-traversal/relative/NUL/oversize guards, all exit codes, invalid
   args, and asserts the fake server has **zero leaked sessions** after
   every command, including failures. Determinism is checked by
   byte-identical repeated output.
2. **Scripted bad-datagram loopback tests:** a tiny in-process UDP
   responder returns truncated/stale/wrong-command/wrong-connection-id
   responses, drops datagrams to force retries/timeouts, and verifies the
   client ignores malformed/stale replies, resends the identical packet,
   exits 3 on transport exhaustion, and still sends UMOUNT in cleanup.
   `umount` is also tested with a server EACCES status (exit 1) and a
   malformed/truncated UMOUNT reply (exit 3 timeout). Raw loopback framing
   tests send malformed/oversize requests to the oracle server and prove
   they are dropped without session/fd mutation.
3. **Real pinned local tnfsd:** starts
   `ROOT/toolchains/.install/bin/tnfsd` (override `A2_TNFSD`) with
   `-b 127.0.0.1 -p <free UDP port> <temporary writable root>` and waits
   for a mount probe. It runs the CLI end-to-end against that process for
   `mount`, `umount`, `stat` (file/dir/root/missing), `open`, `read` (hex,
   chunked, binary bytes, `--output`, missing/EISDIR errors), `checksum`
   (text/binary expected digest match, mismatch exit 1, explicit `--json`),
   `write` (create/truncate, chunked binary, `--input`, append, exclusive
   create, missing/dir errors), plain `dir` and `readdir` alias,
   `--opendirx --wildcard --batch`, `--mountpoint /DIR` reading `/A.TXT`,
   and local path-traversal refusal (no escape file created). Cleanup
   terminates/reaps `tnfsd` and removes
   the temporary tree. The pinned `tnfsd` is a hard test dependency: if
   the binary is missing or not executable the test **fails** with an
   actionable message instead of skipping, so a `SKIP` can never be
   mistaken for `PASS` (`SKIP != PASS`). It does not start the repo's
   long-lived `build/run/tnfsd.pid` service, does not use port 16384, and
   does not touch `build/tnfs-root` or `scripts/tnfs.sh`.
4. **Protocol-operation suite (A2-2334):** `tools/test-tnfs-protocol-ops.py`
   directly exercises the strict codec, in-memory server and
   `TnfsOracleClient` for MOUNT/UMOUNT, OPEN/READ/WRITE/LSEEK/CLOSE, STAT,
   OPENDIR/READDIR/CLOSEDIR and the `ENOENT`/`EBADF`/`EBADFD`/`EACCES`/
   `EEXIST`/`EISDIR`/`ENOTDIR`/`EINVAL`/`ENOSYS`/`EPROTO`/`EBADSESSION`/
   `EOF` status matrix. It pins exact LSEEK request/reply bytes, rejects
   malformed lengths without state mutation and checks a scripted fake
   socket ignores stale/malformed packets, bounds retries/timeouts and
   retransmits identical packets. It is wired into
   `scripts/test-trunk-ci.sh --host-only` and `scripts/test-host-scripts.sh`.
5. **Hygiene/wiring:** AST-checks the client for stdlib-only imports
   (`hashlib`/`zlib` allowed for checksums; no direct socket/subprocess/
   eval/exec/hardware access), checks the doc, host-script wiring and
   host-only trunk CI wiring, and verifies the oracle's own loopback
   safety remains intact.

Run:

```
python3 -I -B tools/test-a2_tnfs_client.py
```

The suite is also run with `-W error::ResourceWarning` during handback
verification. It uses `tempfile.TemporaryDirectory` prefixes
`a2tnfs-client-*` and removes them on cleanup; no `/tmp` scratch remains.

## 4. Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** the CLI/library mount, umount, open, read, checksum,
  write, lseek, dir/readdir and stat operations plus A2-2245 write/append/
  exclusive/read-only/binary/input behavior and A2-2276 SHA-256/CRC32
  checksum expected-digest match/mismatch (exit 1, no JSON) and bad-digest
  local rejection (exit 2); explicit `--json` output byte-identical to the
  default JSON; `umount` reports session/umounted and surfaces UMOUNT
  status/transport failures; local wire-path guard rejects relative/
  traversal/NUL/oversize paths and traversal mountpoints with exit 2 and
  zero sessions; malformed/stale responses are ignored, malformed requests
  are dropped without state mutation, dropped datagrams retry with the
  identical packet and exit 3 at timeout, and UMOUNT cleanup runs after
  failures; zero leaked fake sessions after success and failure;
  deterministic JSON output; exact pinned `tnfsd` loopback interop on a
  writable temporary root including real WRITE/APPEND/EXCL, CHECKSUM,
  UMOUNT, readdir alias, metadata readback and directory listing/OPENDIRX/
  mountpoint roots; tests repeat cleanly and clean up the real server/temp
  root; LSEEK signed `set`/`cur`/`end` offsets, closed-fd and closed-dir
  error paths, malformed request preservation, and bounded stale/malformed/
  timeout retry handling pass in `tools/test-tnfs-protocol-ops.py` and the
  extended client/oracle suites; no guest bytes changed.
- **Tested (HOST commands):** `python3 -I -B -W error::ResourceWarning
  tools/test-a2_tnfs_client.py` (23 tests, repeated deterministic runs),
  `go test -count=1 ./internal/tnfs ./internal/fujinet` (A2-2453 scripted
  UDP + httptest protocol suites; also wired into both host gates),
  `python3 -I -B tools/test-a2_tnfs_oracle.py`,
  `python3 -I -B tools/test-tnfs-protocol-ops.py`,
  `python3 -I -B tools/test-a2_tnfs.py`,
  `python3 -I -B tools/test-a2tnfs.py`,
  `python3 -I -B tools/test-fujinet-tnfsd-host.py`, `bash scripts/test-a2tnfs.sh`,
  `bash scripts/test-trunk-ci.sh --host-only`, `bash -n`/AST/diff checks
  and the host-script wiring gate.
- **Trusted:** the pinned `toolchains/.src/tnfsd` protocol/headers and
  A2-2186 oracle codec are the wire authority; the pinned `tnfsd` binary
  is local toolchain input; UDP loopback semantics of the host kernel;
  writable temporary-root loopback server isolation. Real LAN/Wi-Fi/
  FujiNet hardware, a real remote tnfsd, and UFO/Atari mode are trusted/
  out of scope rather than proven here.
- **Out of scope:** guest/kernel/SDK/VFS/syscall/ABI/card changes; MAME
  boots; TCP TNFS (the pinned tnfsd/UDP protocol is UDP-only here);
  standalone UMOUNT without a prior MOUNT (one-shot sessions always mount
  first); arbitrary sparse/overflow
  seek behavior beyond signed 32-bit LSEEK offsets and uint32 positions;
  UDP option negotiation
  beyond MOUNT; authentication policy/encryption; modifying
  `tools/a2_tnfs_oracle.py`, its vectors, `tools/a2tnfs.py`, `internal/tnfs`,
  or `scripts/tnfs.sh`; real hardware; external network.
