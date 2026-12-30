# a2-tnfs — minimal strict socket-free TNFS host reference (A2-2170)

Status: **HOST reference/design only**. No guest, kernel, syscall, ABI,
socket, device or hardware change. The stdlib-only reference is
`tools/a2_tnfs.py` (17-test oracle `tools/test-a2_tnfs.py`, wired into
`scripts/test-host-scripts.sh`). The canonical socket/UDP client remains
`tools/a2tnfs.py` and is unchanged.

## 1. Trunk-first relation to existing TNFS work

The base main `4353e835` already carried the folded TNFS host client work
from A2-2068, A2-2112 and A2-2142 (`294b52e7`, `bdde762d`, `f33161eb`):

- `tools/a2tnfs.py` (404 lines): TNFS constants, packet envelope codec and
  UDP `TnfsClient`/`TnfsFile`/`TnfsDir` with retries, READDIR paging and
  `ls`/`cat`/`put`/`stat` CLI (opens `socket.AF_INET`/`SOCK_DGRAM`);
- `tools/test-a2tnfs.py` (426 lines, 24 tests): codec plus a threaded
  loopback fake tnfsd bound on `127.0.0.1`;
- `docs/a2tnfs.md` (51 lines) and `scripts/test-a2tnfs.sh` (10 lines);
- no `tools/a2_tnfs.py`, `tools/test-a2_tnfs.py`,
  `docs/architecture/a2-tnfs.md`, and no TNFS entry in
  `scripts/test-host-scripts.sh`.

A2-2170 adds only the requested minimal strict, **socket-free** delta:

- `tools/a2_tnfs.py`: stdlib-only facade loading `tools/a2tnfs.py` via
  `importlib` for the shared command/error/mode constants and exception
  classes, adding a strict exact-length message codec for MOUNT/UMOUNT/
  OPEN/READ/CLOSE/STAT, an in-memory fake file server and an in-process
  loopback client. It does not import or expose `socket`, `TnfsClient`,
  `TnfsFile`, `TnfsDir` or any CLI/transport entry point.
- `tools/test-a2_tnfs.py`: 17 pure in-memory tests covering exact wire
  bytes, strict framing/ranges, fake-server semantics and loopback errors.
- `docs/architecture/a2-tnfs.md`: this design note (companion to
  `docs/a2tnfs.md`).
- `docs/a2tnfs.md`: link to this note; `scripts/test-host-scripts.sh`:
  wire `tools/test-a2_tnfs.py` before the final `ALL PASS` check.

The canonical `tools/a2tnfs.py` and 24-test UDP suite are left unchanged
and are not run by the socket-free A2-2170 gate (the existing socket client
still covers WRITE/LSEEK/TELL/OPENDIR/READDIR/CLOSEDIR and retries).

## 2. TNFS wire format and requested message subset

TNFS is little-endian over UDP in the canonical client; this reference
uses the same packet bytes in memory. Every packet is:

```
request : [seq u8][cmd u8][payload...]
response: [seq u8][cmd|0x80 u8][err i8][payload...]
```

`seq` is echoed by the server (u8 wraparound in the loopback client).
Strings are NUL-terminated UTF-8 cstrings. Packet length is bounded by
`MAX_PACKET = 4096`; READ responses are bounded by
`MAX_READ = MAX_PACKET - 3 = 4093`.

| Command | Id | Request payload | Success response payload |
|---|---:|---|---|
| `MOUNT` | 0x00 | `server\0 mountpoint\0` | `session u16le` |
| `UMOUNT` | 0x11 | `session u16le` | empty |
| `OPEN` | 0x01 | `session u16le mode u8 path\0` | `fd u16le` |
| `READ` | 0x03 | `session u16le fd u16le count u16le` | `data` (`<= count`, `<= MAX_READ`) |
| `CLOSE` | 0x02 | `session u16le fd u16le` | empty |
| `STAT` | 0x10 | `session u16le path\0` | `mode u16le size u32le` |

Open mode bits (shared canonical constants): `MODE_READ=1`,
`MODE_WRITE=2`, `MODE_CREATE=4`, `MODE_APPEND=8`. The minimal fake server is
read-only and accepts only `MODE_READ`; write/create/append opens return
`ERR_INVAL`. `STAT` sets `mode & 0x10` for a directory (`size` 0) and
`mode` 0 for a regular file (`size` = byte length). Error values are signed
i8 codes: `0` ok, `-1` generic, `-2` noent, `-3` badf, `-4` inval, `-5`
exist. The canonical implementation's other commands (`WRITE 0x04`,
`LSEEK 0x05`, `TELL 0x06`, `OPENDIR 0x07`, `READDIR 0x08`,
`CLOSEDIR 0x09`) are intentionally rejected as unsupported by this
minimal facade.

## 3. Strict codec validation

`encode_request`/`decode_request`, `encode_response`/`decode_response` and
the per-command helpers enforce fail-closed validation (`CodecError`):

- `seq`/`want_seq` are plain u8 integers; `cmd`/`want_cmd` must be one of
  the six supported commands; `session`/`fd` are plain u16 integers; `mode`
  is a plain u8; `count` is `0..MAX_READ`; booleans are never accepted.
- Requests are at least 2 bytes and at most `MAX_PACKET`; responses are at
  least 3 bytes and at most `MAX_PACKET`. Trailing or missing payload bytes
  are rejected (exact lengths: UMOUNT 2, READ 6, CLOSE 4; OPEN >= 4; STAT
  >= 3; MOUNT two cstrings).
- Cstrings must be NUL-terminated, contain no embedded NUL and decode as
  valid UTF-8; oversized strings are rejected before building a packet.
- Responses must match the requested `seq` and `cmd|0x80`; error responses
  are surfaced as `TnfsError(code, cmd)` by the high-level decoders while
  `decode_response` returns `(err, payload)` for raw inspection. Success
  payload lengths are exact for MOUNT (2), UMOUNT (0), OPEN (2), CLOSE (0)
  and STAT (6); READ payload must be `<= MAX_READ` and `<= requested count`
  when a count is supplied.
- The fake server decodes strictly before any state mutation: malformed or
  unsupported requests raise `CodecError` and leave files, dirs, sessions,
  fds and allocators unchanged. Semantic protocol errors return a normal
  error packet (`ERR_NOENT`, `ERR_BADF`, `ERR_INVAL`).

## 4. In-memory fake server and loopback client

`InMemoryTnfsServer` (alias `FakeTnfsServer`) holds only Python state:

- **Seeding:** `add_dir(path)` creates missing parents; `add_file(path,
  data)` creates parents and stores/overwrites a bytearray;
  `read_file(path)` returns immutable bytes. Paths are normalized to a
  leading `/` with duplicate/trailing slashes collapsed; empty or NUL
  paths raise `ValueError` in seeding helpers and `ERR_INVAL` over the
  protocol. Directories are never valid file targets.
- **Sessions:** `MOUNT` allocates a deterministic u16 session id (starting
  at 1) and records `(server, mountpoint)`; multiple sessions are
  independent. `UMOUNT` removes the session and closes all fds belonging to
  it; unknown sessions return `ERR_INVAL`.
- **Open/read/close:** `OPEN` requires an existing session and
  `MODE_READ`, rejects directories (`ERR_INVAL`), missing paths
  (`ERR_NOENT`) and unsupported modes (`ERR_INVAL`), and allocates a u16 fd
  (starting at 1). `READ` requires an fd owned by the request session
  (`ERR_BADF` otherwise), reads up to `count` bytes from the cursor, advances
  the cursor and returns an empty payload at EOF; a zero count returns
  empty without advancing. `CLOSE` removes an owned fd (`ERR_BADF` for
  missing/cross-session/closed fds).
- **Stat:** `STAT` returns `(0x10, 0)` for directories and `(0, len)` for
  files; missing paths return `ERR_NOENT`; the root `/` is a directory.
- **Loopback client:** `LoopbackTnfsClient` calls `server.handle` directly,
  increments `seq` modulo 256, assigns/checks the single active session and
  exposes `mount`, `umount`, `open`, `read`, `close`, `stat`; no socket object
  or thread is ever created.

## 5. Host API, tests and gates

`tools/a2_tnfs.py` exports shared constants/errors, `TnfsRequest`,
`TnfsStat`, strict envelope and per-command encode/decode helpers,
`InMemoryTnfsServer`/`FakeTnfsServer` and `LoopbackTnfsClient`. It has no
CLI, no socket import and no network/device path; `not hasattr(m, "socket")`
and absence of canonical socket client attributes are asserted by the test
suite. `tools/test-a2_tnfs.py` (17 tests, pure in-memory) covers exact wire
bytes for all six commands, strict request/response framing and range
checks, error responses, mount/umount sessions, open/read/cursor/EOF,
permissions/error codes, stat/seeding/path normalization, fd/session
isolation and umount cleanup, malformed-request state preservation, READ
boundaries at `MAX_PACKET`, loopback end-to-end/sequence wrap and loopback
error paths. `scripts/test-host-scripts.sh` runs
`python3 -I -B "$REPO_ROOT/tools/test-a2_tnfs.py"` before the final
`ALL PASS` marker.

## 6. Proven / Tested / Trusted / Out of scope

- **Proven (HOST):** base `4353e835` already had the canonical 404-line
  socket/UDP TNFS codec/client and 426-line/24-test suite; A2-2170 adds the
  requested strict socket-free codec, in-memory fake server, loopback client,
  17-test oracle, design note, cross-link and host-scripts wiring with 0
  guest bytes; no sockets, threads, devices or files are opened.
- **Tested:** AST syntax; 17/17 A2-2170 tests twice plus post-commit under
  `-I -B`; host-scripts bash syntax and tmp-guards lint; staged/diff/show
  checks and doc links; guest diff empty; merge-tree vs base and live main;
  scratch/pycache hygiene.
- **Trusted:** the canonical `tools/a2tnfs.py` constants/wire documentation
  and tnfsd protocol table are the reference for command/error/mode values;
  the facade re-exports those constants and does not change the canonical
  UDP client. Real FujiNet/tnfsd interoperability, UDP retry behavior,
  READDIR paging and WRITE/LSEEK semantics are not exercised by this
  socket-free reference.
- **Out of scope:** sockets/UDP/TCP or network devices; real FujiNet/tnfsd;
  WRITE/CREATE/APPEND/LSEEK/TELL/OPENDIR/READDIR/CLOSEDIR commands; CLI;
  canonical `tools/a2tnfs.py` changes; guest/kernel/VFS/ABI/SDK changes;
  MAME/Docker/hardware; performance tuning; folding/pushing/tagging.
