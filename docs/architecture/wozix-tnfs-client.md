# Wozix TNFS client over Uthernet II — host oracle, vectors and wire design (A2-2186)

Status: **HOST reference + wire-format design only**. No guest, kernel, SDK,
VFS, syscall, ABI or card bytes change; no MAME boot, no hardware access.
This task adds the modern-protocol TNFS oracle, deterministic known-good/
known-bad vectors and the guest client design that complements the existing
trunk TNFS pieces. (A2-2334 later extends the same oracle/client with strict
`LSEEK` (0x25) and protocol-operation tests; the baseline below is A2-2186.)

## 1. Trunk-first relation to existing TNFS work

Four TNFS things were already on main before this task; none is modified:

- `tools/a2_tnfs.py` + `tools/test-a2_tnfs.py` + `docs/architecture/a2-tnfs.md`
  (A2-2170): a **socket-free** strict facade for the legacy `a2tnfs.py`
  numbering (six commands only: MOUNT/UMOUNT/OPEN/READ/CLOSE/STAT, 17
  tests). Its design note explicitly excludes OPENDIR/READDIR/CLOSEDIR and
  option coverage.
- `tools/a2tnfs.py` + `tools/test-a2tnfs.py` + `docs/a2tnfs.md`
  (A2-2068/A2-2112/A2-2142): the legacy socket/UDP client + threaded fake
  tnfsd, using command IDs 0x00..0x11 and a 3-byte response header.
- `internal/tnfs/client.go` (A2-2068 era): a minimal Go client for the
  pinned FujiNetWIFI/tnfsd protocol, used to read files/directories back
  from the real `tnfsd` in `make tnfs-test`; no options/auth/READDIRX/oracle.
- `toolchains/.src/tnfsd/tnfs-protocol.md` (pinned
  `FujiNetWIFI/tnfsd @ f32f49c`) + `tnfs.h`/`errortable.h`: the authoritative
  **modern** wire protocol (4-byte header with connection ID, protocol
  version 1.3, command IDs 0x00, 0x01, 0x10..0x18, 0x21..0x29, status
  codes 0x00..0xFF, OPEN flags, OPENDIRX/READDIRX options).

This task fills the missing **modern** delta:

- `tools/a2_tnfs_oracle.py`: stdlib-only UDP **client/server oracle** and
  strict codec implementing MOUNT/UMOUNT/OPEN/READ/WRITE/CLOSE/STAT/LSEEK,
  OPENDIR/READDIR/CLOSEDIR and OPENDIRX/READDIRX with mount, open-flag,
  directory-option and EAGAIN option coverage.
- `tests/protocol/tnfs-oracle-vectors.json`: deterministic known-good and
  known-bad vector document (`a2-tnfs-vectors-v1`, **8 good scenarios / 71
  exact steps**, **27 bad scenarios / 58 steps**) with frozen request and
  response hex bytes and expected statuses/codec errors.
- `tools/test-a2_tnfs_oracle.py`: pure-host test suite (wire codec, server
  semantics, options, UDP loopback client/server, frozen vector replay,
  CLI, AST/hygiene) wired into `scripts/test-host-scripts.sh`.
- `docs/architecture/wozix-tnfs-client.md`: this design note, including the
  Wozix guest client plan over Uthernet II.

## 2. Modern TNFS wire format implemented by the oracle

Reference: `toolchains/.src/tnfsd/tnfs-protocol.md` (protocol version 1.3 /
pinned tnfsd config `PROTOVERSION_MSB=1`, `PROTOVERSION_LSB=3`,
`TIMEOUT=1000 ms`, `MAXMSGSZ=532`). UDP port **16384** is the protocol
default (the legacy Python client's 16345 was a client default, not this
pinned spec).

```
request : [conn_id u16le][seq u8][cmd u8][payload...]
response: [conn_id u16le][seq u8][cmd u8][status u8][payload...]
```

`conn_id` is the session ID returned by MOUNT (request MOUNT sends 0);
`seq` increments per new request and is echoed; responses echo the command
byte (no 0x80 flag in this protocol). Datagram length is bounded by
`MAX_MESSAGE_BYTES = 532`; the server replies with `conn_id=0` and the
server version u16le on MOUNT errors. Status codes are tnfsd `errortable.h`
values: `0x00 OK`, `0x02 ENOENT`, `0x06 EBADF`, `0x07 EAGAIN`, `0x09 EACCES`,
`0x0B EEXIST`, `0x0C ENOTDIR`, `0x0D EISDIR`, `0x0E EINVAL`, `0x15
ENAMETOOLONG`, `0x16 ENOSYS`, `0x1B EPROTO`, `0x1C EBADFD`, `0x21 EOF`,
`0xFF EBADSESSION` (full table in the tool).

| Command | Id | Request payload | Success payload |
|---|---:|---|---|
| MOUNT | 0x00 | `version u16le` (LSB minor, MSB major), `mountpoint\0`, `user\0`, `password\0` | `version u16le`, `retry_ms u16le` |
| UMOUNT | 0x01 | empty | empty |
| OPENDIR | 0x10 | `path\0` | `handle u8` |
| READDIR | 0x11 | `handle u8` | `name\0`; `EOF` status at end |
| CLOSEDIR | 0x12 | `handle u8` | empty |
| OPENDIRX | 0x17 | `diropt u8`, `dirsort u8`, `max_results u16le`, `wildcard\0`, `path\0` | `handle u8`, `match_count u16le` |
| READDIRX | 0x18 | `handle u8`, `count u8` (`0`=fit) | `count u8`, `dir_status u8`, `pos u16le`, entries `[flags u8][size u32le][mtime u32le][ctime u32le][name\0]` |
| READ | 0x21 | `fd u8`, `count u16le` | `actual u16le` + data; `EOF` status at end |
| WRITE | 0x22 | `fd u8`, `count u16le`, data | `written u16le` |
| CLOSE | 0x23 | `fd u8` | empty |
| STAT | 0x24 | `path\0` | 22 bytes: `mode u16`, `uid u16`, `gid u16`, `size u32`, `atime u32`, `mtime u32`, `ctime u32` (all LE) |
| LSEEK | 0x25 | `fd u8`, `whence u8` (`0=SET`, `1=CUR`, `2=END`), `offset i32le` | `position u32le` |
| OPEN | 0x29 | `flags u16le`, `mode u16le`, `path\0` | `fd u8` |

Option and extension coverage implemented by the oracle:

- **MOUNT options:** client version tuple (v1.2/v1.3 accepted against a
  server v1.3; major mismatch or minor > server -> `EPROTO`), mountpoint
  subdirectory root (`/` default, `/DIR` verified to be a directory),
  optional user/password cstrings, server `credentials` map (missing/wrong
  -> `EACCES`), configurable `min_retry_ms` (default 1000, returned in the
  MOUNT reply), deterministic lowest-free u16 session IDs starting at 1.
- **OPEN options:** access `O_RDONLY=0x0001`, `O_WRONLY=0x0002`,
  `O_RDWR=0x0003`; `O_APPEND=0x0008`, `O_CREAT=0x0100`, `O_TRUNC=0x0200`,
  `O_EXCL=0x0400`; create mode `0..0o7777` with owner read/write permission
  checks, `EEXIST`/`EISDIR`/`ENOTDIR`/`ENOENT`/`EACCES`/`EINVAL`/`EMFILE`
  outcomes; lowest-free fd slots 0..15 with reuse after CLOSE; read/write
  direction checks (`EBADF` vs `EBADFD`).
- **Directory options:** `TNFS_DIROPT_NO_FOLDERSFIRST=0x01`,
  `NO_SKIPHIDDEN=0x02`, `NO_SKIPSPECIAL=0x04`, `DIR_PATTERN=0x08`,
  `NO_FOLDERS=0x20` (`TRAVERSE=0x10` rejected `EINVAL` as out of scope);
  `TNFS_DIRSORT_NONE=0x01`, `CASE=0x02`, `DESCENDING=0x04`,
  `MODIFIED=0x08`, `SIZE=0x10`; wildcard `*`/`?` case-insensitive with `?`
  not matching `.`, files-only by default and directories too under
  `DIR_PATTERN`; max_results cap; opaque hidden/special semantics matching
  tnfsd's dot-name rules; READDIRX batching, `dirpos`, `TNFS_DIRSTATUS_EOF`
  (`0x01`), and EOF status.
- **LSEEK (A2-2334):** command `0x25`; strict 6-byte request and 4-byte
  reply, signed `i32le` offset with `0`/`1`/`2` whence, open-fd validation,
  negative/overflow position rejection (`EINVAL`), closed/invalid fd
  `EBADFD`, and position preservation on error; exposed through
  `TnfsOracleClient.lseek` and the host CLI's one-shot `lseek` command.
- **EAGAIN backoff:** a server option returns `EAGAIN 0x07` plus
  `retry_ms u16le` once; the client honours the backoff and resends the
  identical packet with the same sequence number.
- **Strict fail-closed codec:** exact payload lengths, NUL-terminated valid
  UTF-8 cstrings, no trailing bytes, integer/range checks rejecting bools,
  packet size <=532, READ payload length match and <=512, READDIRX count
  match; malformed requests raise `TnfsCodecError` before any state
  mutation (the UDP server drops them without a reply, matching tnfsd's
  unterminated-MOUNT behaviour).

A2-2330 also makes the reference host client fail closed locally: it
validates host strings and finite timeouts at `TnfsOracleClient`
construction, bounds `read_all` at 1 MiB, and caps `listdir`/`listdirx` at
4096 entries (with a 256-page ceiling for non-EOF READDIRX replies).

The oracle's in-memory filesystem is deterministic (fixed clock
`1700000000`, seeded tree, no host file I/O): metadata `mode`/`uid`/`gid`/
`size`/`atime`/`mtime`/`ctime`, virtual `.` and `..`, hidden dot names
flagged, special `.`/`..` flagged, root mode `0o040755`, files mode
`0o100644` unless seeded otherwise. The UDP server binds `127.0.0.1` only;
tests use an ephemeral loopback port. The reference CLI supports
`--self-test`, `--validate-vectors FILE`, `--demo`, `--decode-request HEX`
and `--decode-response HEX`.

## 3. Deterministic known-good/known-bad vectors

`tests/protocol/tnfs-oracle-vectors.json` (`a2-tnfs-vectors-v1`) is a frozen
artifact replayed by `tools/a2_tnfs_oracle.py --validate-vectors` and the
test suite. Each vector has `setup` (deterministic tree metadata), optional
`server_opts`, `steps` and expected outcomes:

- **Good (8 scenarios, 71 steps):** anonymous MOUNT v1.2/UMOUNT; authenticated
  MOUNT v1.3 on `/DIR` with retry_ms 250; OPEN read-only + partial/rest/EOF
  READ + CLOSE; the full OPEN flags matrix (CREAT/TRUNC/WRONLY, APPEND,
  RDWR, EXCL, permissions, invalid access/flags, EISDIR); STAT file/dir/
  empty/missing with exact 22-byte payloads; plain OPENDIR/READDIR including
  `.`, `..`, dotfile, EOF and CLOSEDIR; OPENDIRX default filtering/wildcard
  and READDIRX count=1 pagination with `dirpos`/EOF flag; OPENDIRX option
  matrix (hidden/special/no-folders-first/size-descending, DIR_PATTERN,
  DIRSORT_NONE + max_results).
- **Bad (27 scenarios, 58 steps):** version `EPROTO`, credential `EACCES`,
  unterminated MOUNT codec error, unknown session `EBADSESSION`, unknown
  command `ENOSYS`, missing file `ENOENT`, exclusive `EEXIST`, read-only
  write `EACCES`, directory open `EISDIR`, invalid flags/mode/options
  `EINVAL`, trailing/truncated payload codec errors, bad fd `EBADFD` vs
  direction `EBADF`, plain-handle READDIRX `EINVAL`, file OPENDIR `ENOTDIR`,
  bad directory handles `EBADF`, missing STAT `ENOENT`, UMOUNT payload codec
  error, 3-byte header codec error, 533-byte oversize request codec error.

Every frozen step includes exact request and response hex (or expected
codec error substring); `test_vector_file_independent_mutation_detection`
proves that mutating a frozen byte/status makes replay fail. `tests`
also validate round-trip codec functions independently so the vectors are
not generated at test time.

## 4. Wozix guest TNFS client over Uthernet II — design

**Scope of this section:** a design for a future Wozix/maux **userland**
TNFS client library/utility using the existing kernel socket descriptors on
the Uthernet II W5100. Nothing here is implemented by A2-2186; it is the
wire/ABI plan needed before guest bytes are written.

### 4.1 Transport: existing `<ksock.h>` UDP path, not direct chip pokes

The Uthernet II is a WIZnet W5100 with 4 hardware sockets. Wozix already has
the socket-driver ABI (`os/maux/direct/drv/sock-abi.md`) and
`w5100.drv` (`$E200`), exposed to maux programs through `<ksock.h>`:

```c
int ksock_open(int type, const unsigned char *addr, unsigned port,
               unsigned lport);          /* type=KSOCK_UDP (2) */
int ksock_status(int fd);
int read(int fd, void *buf, unsigned n);   /* one UDP datagram */
int write(int fd, const void *buf, unsigned n); /* one datagram */
int maux_poll(unsigned char fd_mask, unsigned long deadline_ticks);
int close(int fd);
```

- TNFS uses one `KSOCK_UDP` socket to the server IPv4 address and UDP port
  **16384** (the resolver path `/etc/hosts` or `maux_resolve_chip` can
  supply the IPv4 address; no DNS/TCP required by TNFS itself).
- **One datagram per TNFS request/response**, one request in flight. The
  W5100 driver reports a whole UDP datagram per `read` (up to 2048 bytes
  with the A2-1296 driver; older driver builds cap at 255 bytes) and a
  `write` is one datagram (past the driver cap it is refused whole). The
  client must therefore check every `write` return and bound response
  buffers. `maux_poll` with a deadline from `maux_tick` implements timeouts
  without busy-waiting; there is no interrupt-handler chip access.
- The W5100 has only four hardware sockets and 2 KiB TX/RX rings per socket
  by default (`w5100.drv` sets RMSR/TMSR `$55`). A TNFS client owns one
  socket; concurrent sessions or HTTP/etc. compete for the remaining three.
  `EMFILE`/`ENODEV`/`ENOSYS` from `ksock_open` are reported as `ENODEV`/
  `EMFILE` to the caller; CoGS/no-socket machines fail closed (no serial
  fallback in this thin library).
- **Driver compatibility profile:** the pinned tnfsd protocol allows 532-byte
  datagrams, but the documented older `w5100.drv` UDP cap is 255 bytes.
  Define a guest `TNFS_MAX_DATAGRAM` of 532 when the environment reports the
  modern driver, and a conservative compatibility profile with
  `TNFS_READ_CHUNK = 240` bytes (response 5 header + 2 length + 240 = 247
  <= 255) and bounded mount/user/password/path/name lengths so every
  request and reply fits 255 bytes. The client must never silently send a
  datagram the transport refuses; it returns `ENAMETOOLONG`/`EINVAL` before
  writing. On the modern 2048-byte UDP driver, `TNFS_READ_CHUNK = 512`
  matches tnfsd `MAX_IOSZ`; the wire profile is otherwise identical.

### 4.2 Library shape and ABI (proposal)

Suggested future guest files (not created here): `sdk/maux/include/tnfs_client.h`
and `sdk/maux/common/tnfs_client.c`, plus a thin `/bin/tnfs` utility
(`mount`, `ls`, `cat`, `stat`). No kernel changes and no new syscalls are
required; it sits on `read`/`write`/`close`/`maux_poll`/`ksock_open`.

```c
#define TNFS_UDP_PORT       16384u
#define TNFS_VERSION_MAJOR  1
#define TNFS_VERSION_MINOR  3
#define TNFS_READ_CHUNK     240u   /* or 512 on modern W5100 driver */

struct tnfs_session {
    unsigned char ip[4];
    unsigned int  port;
    int           sock;          /* one KSOCK_UDP fd */
    unsigned char seq;           /* incremented for each new request */
    unsigned short sid;          /* conn_id returned by MOUNT */
    unsigned short version;      /* server version (LSB minor, MSB major) */
    unsigned short retry_ms;     /* server minimum retry from MOUNT */
    unsigned long  timeout_ticks;
    unsigned char  retries;
    unsigned char  pkt[532];     /* one request/response workspace */
};

int tnfs_mount(struct tnfs_session *s, const unsigned char ip[4],
               unsigned short port, const char *mountpoint,
               const char *user, const char *password);
int tnfs_umount(struct tnfs_session *s);
int tnfs_open(struct tnfs_session *s, const char *path,
              unsigned short flags, unsigned short mode);
int tnfs_read(struct tnfs_session *s, unsigned char fd, void *buf,
              unsigned short count, unsigned short *got);
int tnfs_write(struct tnfs_session *s, unsigned char fd, const void *buf,
               unsigned short len, unsigned short *wrote);
int tnfs_close(struct tnfs_session *s, unsigned char fd);
int tnfs_stat(struct tnfs_session *s, const char *path,
              struct tnfs_stat *out);
int tnfs_opendir(struct tnfs_session *s, const char *path);
int tnfs_readdir(struct tnfs_session *s, unsigned char handle,
                 char *name, unsigned int cap);
int tnfs_closedir(struct tnfs_session *s, unsigned char handle);
int tnfs_opendirx(struct tnfs_session *s, const char *path,
                  unsigned char diropt, unsigned char dirsort,
                  unsigned short max_results, const char *wildcard,
                  unsigned short *total);
int tnfs_readdirx(struct tnfs_session *s, unsigned char handle,
                  unsigned char count, struct tnfs_dir_entry *out,
                  unsigned int cap, unsigned int *n_out,
                  unsigned char *dir_status);
```

Design constraints:

- **Memory:** no heap allocation, no recursion, one fixed 532-byte packet
  workspace in `tnfs_session` (caller-owned; can live in the caller's bank
  or static BSS) plus bounded caller-provided name/metadata buffers. Avoid
  6502 C stack growth: parsing walks the response with indices and length
  checks only; no `memcpy` of the whole packet unless required. Use
  16-bit lengths carefully (`unsigned short` for u16le, `unsigned long`
  for u32 fields/stat size) and validate every `read` count before copying.
- **Wire state machine:** every request increments `seq` (u8 wrap); MOUNT
  uses `conn_id=0`; responses must match the queued `conn_id`, `seq` and
  command byte, otherwise the datagram is treated as stale/foreign and
  ignored until the per-attempt deadline (same sequence is resent on
  timeout; server caches per-seq replies so WRITE is not applied twice).
  `retry_ms` from the MOUNT reply is the floor for retry timing; `EAGAIN`
  status carries a little-endian backoff u16 and must be honoured before
  resending the identical packet. Convert milliseconds to 60 Hz ticks with
  a safe ceiling (e.g. `(ms * 60 + 999) / 1000`) without 32-bit overflow;
  `maux_poll` deadline uses `maux_tick` ticks. Default attempt timeout
  ~1000 ms + retries (3) and no more than one request in flight.
- **Path and option semantics:** absolute `/` paths, `/` separator, reject
  `..` segments, bound path/name/string lengths to `TNFS_MAX_PATH=255`
  before building a datagram; no symlink resolution. OPEN flags are the
  modern 16-bit values (`O_RDONLY` .. `O_EXCL`, write-only flags require
  write access); STAT mode uses POSIX `S_IFMT` (`0o170000`, `S_IFDIR
  0o040000`, `S_IFREG 0o100000`) and returns 32-bit size plus timestamps
  as `unsigned long`; READDIR returns one NUL-terminated name per call and
  `EOF` at end; OPENDIRX/READDIRX optional initially but the parser should
  know their payload shape.
- **Error mapping:** TNFS status -> maux `errno`: `0x02 -> ENOENT`,
  `0x06 -> EBADF`, `0x07 -> EAGAIN` (retry after backoff), `0x09 -> EACCES`,
  `0x0B -> EEXIST`, `0x0C -> ENOTDIR`, `0x0D -> EISDIR`, `0x0E -> EINVAL`,
  `0x15 -> ENAMETOOLONG`, `0x16 -> ENOSYS`, `0x21 -> EOF` (0 bytes read,
  directory end), `0x1B -> EPROTO`, `0x1C -> EBADF` (bad fd), `0xFF ->
  EBADSESSION`/`EIO`; transport failures -> `EIO`/`ETIMEDOUT`, invalid
  responses -> `EIO`/`EPROTO` and close/fail closed.
- **Security:** TNFS is plaintext UDP with no encryption or strong
  authentication; user/password cstrings are optional and must not be sent
  on untrusted networks. Validate response status, command echo, lengths
  and NUL termination before any state change; reject oversized or
  truncated replies; never let a server response write outside the caller's
  buffers.
- **Concurrency/IRQ:** library calls are ordinary userland syscalls; they
  never touch W5100 registers directly, never mask IRQs themselves, and
  remain non-reentrant per session (one request in flight). The W5100
  driver serializes chip access and preserves mapping/IRQ rules
  (`sock-abi.md`); a process exit closes the socket fd and frees the
  hardware socket.

### 4.3 Qualification path (future, outside this HOST task)

1. Host oracle + frozen vectors (this task) as the wire oracle.
2. Guest host-side compile/unit tests against a mocked `<ksock.h>` plus the
   Python oracle over loopback, using `a2emu65` for CPU-level tests.
3. Headless MAME Uthernet II (`--w5100`) with the host oracle on a
   container/loopback port, covering mount/open/read/readdir/stat/close and
   option paths, 255 vs 2048 datagram profiles.
4. Physical bench slot 3 Uthernet II with an owner-authorized lease and
   real tnfsd, including W5100 ring/socket exhaustion and reset behavior.
   No guest bytes or MAME/hardware claims are made by A2-2186.

## 5. Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** modern TNFS 1.3 wire codec and UDP client/server
  oracle match the pinned tnfsd protocol subset and option constants;
  MOUNT/UMOUNT/OPEN/READ/WRITE/CLOSE/STAT/LSEEK/OPENDIR/READDIR/CLOSEDIR/
  OPENDIRX/READDIRX work over loopback UDP with deterministic metadata;
  mount/version/auth/mountpoint/retry, open flags/modes/permissions, all
  supported directory options, READDIRX pagination/EOF flag and EAGAIN
  backoff are exercised; strict codecs reject malformed/oversize/trailing
  packets without mutating state; frozen known-good (8 scenarios/71 steps)
  and known-bad (27/58) vectors replay byte-exact; the design note gives a
  concrete no-new-syscall guest client plan over the existing Uthernet II
  `<ksock.h>` UDP path.
- **Tested:** codec exact bytes and strict validation for every command;
  server semantics/errors/state preservation; deterministic filesystem;
  option matrix; UDP loopback end-to-end via `TnfsOracleClient`; EAGAIN
  retry; transport timeout via fake socket; vector mutation detection;
  CLI self-test/demo/validate/decode/exit codes; AST stdlib-only/no external
  network; host-scripts wiring; twice deterministic suite; tmp-guards;
  diff-check; 0 guest bytes.
- **Trusted:** the pinned `tnfs-protocol.md` and tnfsd headers are the
  authority for wire constants; real FujiNet/tnfsd interoperability, real
  W5100 ring timing, MAME Uthernet II behavior and physical bench behavior
  are not proven here. The oracle is an in-memory deterministic reference,
  not a real filesystem/tnfsd replacement; TCP TNFS, WRITE-in-place edge
  cases beyond the documented options, `.ignore` globbing, TRAVERSE, and
  symlink semantics are outside this delta.
- **Out of Scope:** guest/kernel/VFS/SDK bytes or builds; MAME/Docker/
  hardware/serial; changing existing A2-2170/A2-2068/A2-2112/A2-2142 TNFS
  tools/tests/docs; TCP TNFS; TELL/MKDIR/RMDIR/UNLINK/CHMOD/RENAME/SIZE/FREE
  commands beyond what the oracle subset implements;
  passing credentials over untrusted networks; push/PR/tag/fold (branch is
  staged for non-author verify+fold).
