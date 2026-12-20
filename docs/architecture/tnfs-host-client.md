# Host-side FujiNet TNFS 1.3 client (A2-2210)

Status: **HOST client, CLI, tests and design only**. No guest, kernel, SDK,
VFS, syscall, ABI, card, firmware, MAME, Docker or hardware change.
The new host tool is `tools/a2_tnfs_client.py`, with a host-only test suite
`tools/test-a2_tnfs_client.py` (9 tests) wired into `scripts/test-host-scripts.sh`.
It talks loopback UDP to either the in-process `TnfsOracleServer` fake or
the real pinned `toolchains/.install/bin/tnfsd` started by the test.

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
      |  operation (stat/open/read/dir)
      |  UMOUNT in finally; socket always closed
      v
UDP 127.0.0.1:<ephemeral>  or  real tnfsd -b 127.0.0.1 -p <port> -r <root>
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
- **Local limits before/after wire.** `--chunk`, `--max-bytes`,
  `--flags`, `--mode`, `--diropt`, `--dirsort`, `--max-results`,
  `--batch`, `--timeout`, `--retries`, `--port` and `--version` are
  validated fail-closed; codec/usage/local errors exit 2.

### Commands and JSON results

Global options come before the subcommand:
`--host`, `--port`, `--timeout`, `--retries`, `--mountpoint`, `--user`,
`--password`, `--version` (`MAJOR.MINOR`, default `1.3`).

| Command | Wire operations | JSON schema / key fields |
|---|---|---|
| `mount` | `MOUNT`, `UMOUNT` | `a2-tnfs-client-mount-v1`: `host`, `port`, `mountpoint`, `session`, `version` `[major, minor]`, `retry_ms`, `umounted: true` |
| `stat PATH` | `MOUNT`, `STAT`, `UMOUNT` | `a2-tnfs-client-stat-v1`: `path`, `stat` `{mode, mode_octal, uid, gid, size, atime, mtime, ctime, is_dir, is_file}` |
| `open PATH [--flags N] [--mode OCTAL]` | `MOUNT`, `OPEN`, `STAT`, `CLOSE`, `UMOUNT` | `a2-tnfs-client-open-v1`: `path`, `fd`, `flags`, `mode`, `mode_octal`, `stat` |
| `read PATH [--chunk N] [--max-bytes N] [--output FILE]` | `MOUNT`, `OPEN O_RDONLY`, `READ` loop to EOF/512, `CLOSE`, `UMOUNT` | `a2-tnfs-client-read-v1`: `path`, `bytes`, `output` (or `null`), `data_hex` (hex, or `null` when `--output` writes raw bytes) |
| `dir PATH` | `MOUNT`, `OPENDIR`, `READDIR` loop, `CLOSEDIR`, `UMOUNT` | `a2-tnfs-client-dir-v1`: `path`, `opendirx: false`, `total`, `count`, `entries: [{name}]` |
| `dir PATH --opendirx ...` | `MOUNT`, `OPENDIRX`, `READDIRX` loop, `CLOSEDIR`, `UMOUNT` | `a2-tnfs-client-dir-v1`: `path`, `opendirx: true`, `total`, `count`, `entries: [{name, flags, size, mtime, ctime}]` |

`dir --opendirx` accepts `--diropt`, `--dirsort`, `--max-results`,
`--wildcard` and `--batch`; supplying any of those without `--opendirx`
is a usage error (exit 2). `read --max-bytes` defaults to 1 MiB and fails
with exit 2 before returning oversized data; `--output` writes raw bytes
and omits `data_hex` so binary payloads never have to appear in logs.

### Exit codes and errors

| Code | Meaning |
|---:|---|
| 0 | success; exactly one JSON object on stdout, nothing on stderr |
| 1 | TNFS status error (`ENOENT`, `EACCES`, `EPROTO`, `EISDIR`, ...), stderr `a2-tnfs-client: <NAME> (0xNN) on <CMD>` |
| 2 | usage, codec, local validation (`--version`, limit exceeded, bad option) or output-write error |
| 3 | UDP transport/network error after configured retries |

## 3. Test design (SKIP != PASS)

`tools/test-a2_tnfs_client.py` uses pure host stdlib and loopback UDP:

1. **In-process fake server:** starts `TnfsOracleServer` on ephemeral
   `127.0.0.1`; exercises `mount`, `stat`, `open`, `read` (small, chunked,
   empty, binary safe, `--output`, `--max-bytes`), plain `dir`,
   `--opendirx` with wildcard/batch/max-results, credentials/mountpoint/
   protocol-version options, all exit codes, invalid args, and asserts the
   fake server has **zero leaked sessions** after every command, including
   failures. Determinism is checked by byte-identical repeated output.
2. **Real pinned local tnfsd:** starts
   `ROOT/toolchains/.install/bin/tnfsd` (override `A2_TNFSD`) with
   `-b 127.0.0.1 -p <free UDP port> -r <temporary root>` and waits for a
   mount probe. It runs the CLI end-to-end against that process for
   `mount`, `stat` (file/dir/root/missing), `open`, `read` (hex, chunked,
   binary bytes, `--output`, missing/EISDIR errors), plain `dir`,
   `--opendirx --wildcard --batch`, and `--mountpoint /DIR` reading
   `/A.TXT`. Cleanup terminates/reaps `tnfsd` and removes the temporary
   tree. The pinned `tnfsd` is a hard test dependency: if the binary is
   missing or not executable the test **fails** with an actionable message
   instead of skipping, so a `SKIP` can never be mistaken for `PASS`
   (`SKIP != PASS`). It does not start the repo's long-lived
   `build/run/tnfsd.pid` service, does not use port 16384, and does not
   touch `build/tnfs-root` or `scripts/tnfs.sh`.
3. **Hygiene/wiring:** AST-checks the client for stdlib-only imports and
   no direct socket/subprocess/eval/exec/hardware access, checks the doc
   and host-script wiring, and verifies the oracle's own loopback safety
   remains intact.

Run:

```
python3 -I -B tools/test-a2_tnfs_client.py
```

The suite is also run with `-W error::ResourceWarning` during handback
verification. It uses `tempfile.TemporaryDirectory` prefixes
`a2tnfs-client-*` and removes them on cleanup; no `/tmp` scratch remains.

## 4. Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** the CLI/library mount, open, read, dir and stat
  operations and option/error/exit-code behavior against the deterministic
  in-process fake; zero leaked fake sessions after success and failure;
  deterministic JSON output; exact pinned `tnfsd` loopback interop for the
  same read-only command subset, including bytes, directory listing,
  OPENDIRX wildcard/batching and mountpoint roots; tests repeat cleanly
  twice and clean up the real server/temp root; no guest bytes changed.
- **Tested (HOST commands):** `python3 -I -B tools/test-a2_tnfs_client.py`
  (twice, normalized determinism, `-W error::ResourceWarning`),
  `python3 -I -B tools/test-a2_tnfs_oracle.py`,
  `python3 -I -B tools/test-a2_tnfs.py`, `bash -n`/tmp-guard checks and
  the host-script wiring gate.
- **Trusted:** the pinned `toolchains/.src/tnfsd` protocol/headers and
  A2-2186 oracle codec are the wire authority; the pinned `tnfsd` binary
  is local toolchain input; UDP loopback semantics of the host kernel.
  Real LAN/Wi-Fi/FujiNet hardware, a real remote tnfsd, and UFO/Atari
  mode are trusted/out of scope rather than proven here.
- **Out of scope:** guest/kernel/SDK/VFS/syscall/ABI/card changes; MAME
  boots; TCP TNFS; WRITE/APPEND/LSEEK/TELL CLI commands; UDP option
  negotiation beyond MOUNT; authentication policy/encryption; modifying
  `tools/a2_tnfs_oracle.py`, its vectors, `tools/a2tnfs.py`, `internal/tnfs`,
  or `scripts/tnfs.sh`; real hardware; external network.
