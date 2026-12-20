# 9P2000 host codec and in-memory loopback server (A2-2082, msize + VFS mapping A2-2147, protocol hardening A2-2335/A2-2402/A2-2474)

Status: host-side library only. No guest change, no network beyond loopback.
The companion Wozix VFS adapter design is
[9p2000-wozix-vfs-mapping.md](9p2000-wozix-vfs-mapping.md). The minimal
strict host-reference facade and 19-test oracle (A2-2166, hardened by
A2-2271/A2-2297/A2-2335) are in
[a2-9p.md](a2-9p.md) (`tools/a2_9p.py`, `tools/test-a2_9p.py`).

## Why

Future Apple II Lab work (Fun & Demo: 9P2000) may want a guest 9P2000
client, or a host file service a guest can reach over its network stack.
Before either side exists, the wire contract needs a small, testable host
reference: a codec that packs/unpacks every 9P2000 message exactly, and a
minimal server a client can be tested against without booting a guest.

## What shipped

- `tools/a2-9p2000.py` — codec + `InMemoryServer` + `LoopbackClient`:
  - Wire format: `size[4] type[1] tag[2]`, little-endian throughout.
    Strings are `len[2] + bytes` (no NUL). Qids are 13 bytes
    (`type[1] vers[4] path[8]`). Stats use the `size[2]`-prefixed layout
    (size excludes itself), matching Rstat/Twstat on the wire.
  - Messages: version, attach, auth (rejected), walk (incl. `.`/`..` and
    partial walks; successful `newfid == fid` updates the fid), open, create,
    read, write, clunk, remove, stat, wstat (truncate/extend + mode only), flush,
    error.
  - Message-size limits: the codec rejects encoded/decoded frames above
    `MAX_MSG` (1 MiB) and `msize` must be in `MIN_MSIZE=256..MAX_MSG`.
    `Tversion` negotiates `min(server, client)`; a known version with
    `msize < 256` returns `Rerror`, unknown versions return `Rversion
    "unknown"`. The server rejects requests larger than negotiated `msize`
    with `Rerror`, clamps `Rread` to `msize - 11` bytes of data, and refuses
    replies that would exceed `msize`; `LoopbackClient` enforces the same
    negotiated limit in both directions.
  - Server state is a small in-memory tree (`add_file`/`add_dir` seed it).
    Directory reads return packed stats at an offset, like a real 9P server.
  - Transports: direct in-process dispatch, and TCP bound to 127.0.0.1
    only — non-loopback hosts are refused before binding/connecting.
  - **A2-2335 hardening:** strict Stat/string/bytes/qid/stat type checks in
    the encoder and bounded `Stat.unpack` (inner fields stay inside the
    declared stat size and never leak `struct.error`); `pack_stat` is
    implemented and exported; `LoopbackClient.read_all` is bounded by
    `MAX_READ_BYTES` (1 MiB) with validated chunk/max arguments, and READ /
    WRITE replies longer than requested/written fail closed; server rejects
    reserved `NOFID`, non-`NOFID` attach `afid`, reserved open-mode bits,
    already-open `Tcreate` fids, non-empty directory removal, 33-bit READ
    offsets, and protects `ORCLOSE`/`Tremove` from unlinking a replacement
    file by identity; `Tremove` always clunks the fid, even on failure;
    `Twstat` preserves the directory mode bit and loopback TCP validates
    IPv4/port bounds before socket creation; A2-2402 adds Twstat
    zero-fill extension capped at `MAX_FILE_SIZE`, `LoopbackClient.flush`,
    thread-per-connection loopback TCP, and `--path=<p>` CLI spelling.
  - **A2-2474 hardening:** zero-length `Twrite` is a no-op (never zero-fills
    to an offset), walks from a non-directory fid reject `.`/`..`/child
    names (empty walk still clones), `Tcreate` rejects NUL names, regular
    files opened with `OEXEC`, and directories opened with write modes
    without mutating the tree, and `LoopbackClient.walk` bounds arbitrary
    iterables at `MAXWELEM` without exhausting oversized/infinite generators.
- `tools/test-a2-9p2000.py` — 45 pure-host tests: codec round-trips for
  every message family, exact wire layout for Tversion and for the
  qid-bearing messages (Rattach/Rwalk/Ropen/Rcreate/Rstat, built from
  the spec with `struct.pack` only), bad-frame/truncated/trailing rejection
  across every message family, malformed-payload and size-ceiling checks,
  walk/`..`/partial-walk/same-fid semantics, create/write zero-fill,
  permission errors, stat fields, directory reads, remove, wstat truncate/extend, client flush,
  version negotiation and `Tversion` fid reset, `msize` negotiation,
  read/write/directory clamping and refusal, `--json` CLI diagnostics,
  host-helper/walk confinement, malformed-stat/range bounds, and real
  loopback-TCP fragmented/coalesced/truncated round-trips.
- `tools/test-9p2000-host-protocol.py` — 18 pure-host tests (13 added by
  A2-2335; 5 A2-2474 hardening tests) covering exact requested T/R wire
  round-trips, strict payload/field validation and stat boundaries, server
  fid/open/create/remove/ORCLOSE/offset/mode guards, non-directory walk
  confinement, zero-length writes and NUL/illegal-create guards, bounded
  client reads/iterables and malicious replies, malformed core-frame drops
  with no state mutation, strict-facade inheritance, loopback TCP endpoint
  validation and both `--json` CLIs, with source/gate/doc wiring assertions.

## Design choices and limits

- **Errors are strings.** Server failures return `Rerror` with a Plan 9
  style message (`fid not found`, `permission denied`, ...); the client
  raises `NinePError` carrying that string. Malformed frames raise
  `ProtocolError` locally and are dropped by the server (they cannot be
  tagged reliably).
- **Version negotiation is strict.** Only `9P2000` is offered. When there
  is no common version the server replies `unknown`, per `version(5)`;
  `9P2000.u` extensions (unix ids, etc.) are out of scope. `Tversion` resets
  the server's fid table.
- **`msize` is enforced, not advisory.** `MIN_MSIZE` is 256 and `MAX_MSG` is
  1 MiB; a client offering > `MAX_MSG` is capped by the server's configured
  limit. Oversized requests get `Rerror` (or are dropped if the frame cannot
  even be decoded), reads are clamped so `Rread` fits, and clients reject
  local sends or replies beyond the negotiated size.
- **No auth, no permissions model.** `Tauth` is refused; attach always
  succeeds. Open-mode access bits are checked only for read-vs-write.
- **Single tree, single lock.** The server holds one lock per dispatch;
  TCP connections run on one thread each (an idle client no longer blocks
  later clients), but concurrent TCP clients still share one fid table,
  which is fine for tests but is not a per-connection server. A real
  deployment needs per-connection fid tables.
- `iounit` is reported as 0 ("server decides" / unlimited within msize);
  clients must honour `msize` instead.
- `LoopbackClient.read_all` defaults to at most `MAX_READ_BYTES` (1 MiB)
  per call; `MAX_FILE_SIZE` remains the in-memory server file ceiling
  (256 MiB). Reads and writes reject offsets above 32 bits.

## How a guest client would use this later

A guest implementation needs the same constants (type ids 100–127, tag
rules, qid/stat layouts, qid byte order and msize limits) and the same
partial-walk semantics: `Rwalk` returns qids for the elements walked; on
success the client clones its fid to `newfid` (or updates `fid` when they are
identical). This host library is the reference oracle for such a port: feed
guest-produced bytes to `decode_message`, and feed `encode_message` output to
the guest server side in loopback tests. The Wozix VFS operation/qid/stat/
error mapping is specified separately in
[9p2000-wozix-vfs-mapping.md](9p2000-wozix-vfs-mapping.md).

## Evidence

`timeout 60 python3 -I -B tools/test-a2-9p2000.py` → `Ran 45 tests ... OK`;
`python3 -I -B tools/test-9p2000-host-protocol.py` → `Ran 18 tests ... OK`;
`python3 -I -B tools/test-a2_9p.py` → `Ran 19 tests ... OK`.
Trusted, not exercised: conformance against a real Plan 9 / u9fs /
diode9 server or a guest client — no such peer was available host-side.
