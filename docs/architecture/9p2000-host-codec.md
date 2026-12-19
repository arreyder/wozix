# 9P2000 host codec and in-memory loopback server (A2-2082)

Status: host-side library only. No guest change, no network beyond loopback.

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
    partial walks), open, create, read, write, clunk, remove, stat,
    wstat (truncate + mode only), flush, error.
  - Server state is a small in-memory tree (`add_file`/`add_dir` seed it).
    Directory reads return packed stats at an offset, like a real 9P server.
  - Transports: direct in-process dispatch, and TCP bound to 127.0.0.1
    only — non-loopback hosts are refused before binding/connecting.
- `tools/test-a2-9p2000.py` — 22 pure-host tests: codec round-trips for
  every message family, exact wire layout for Tversion and for the
  qid-bearing messages (Rattach/Rwalk/Ropen/Rcreate/Rstat, built from
  the spec with `struct.pack` only), bad-frame
  rejection, walk/`..`/partial-walk, create/write zero-fill, permission
  errors, stat fields, directory reads, remove, wstat truncate, version
  negotiation, and a real loopback-TCP round-trip.

## Design choices and limits

- **Errors are strings.** Server failures return `Rerror` with a Plan 9
  style message (`fid not found`, `permission denied`, ...); the client
  raises `NinePError` carrying that string. Malformed frames raise
  `ProtocolError` locally and are dropped by the server (they cannot be
  tagged reliably).
- **Version negotiation is strict.** Only `9P2000` is offered. When there
  is no common version the server replies `unknown`, per `version(5)`;
  `9P2000.u` extensions (unix ids, etc.) are out of scope.
- **No auth, no permissions model.** `Tauth` is refused; attach always
  succeeds. Open-mode access bits are checked only for read-vs-write.
- **Single tree, single lock.** The server holds one lock per dispatch;
  concurrent TCP clients would share fid space, which is fine for tests
  but is not a per-connection server. A real deployment needs
  per-connection fid tables.
- `iounit` is reported as 0 ("server decides" / unlimited within msize);
  clients must honour `msize` instead.

## How a guest client would use this later

A guest implementation needs the same constants (type ids 100–127, tag
rules, qid/stat layouts) and the same partial-walk semantics: `Rwalk`
returns qids for the elements walked; on success the client clones its
fid to `newfid`. This host library is the reference oracle for such a
port: feed guest-produced bytes to `decode_message`, and feed
`encode_message` output to the guest server side in loopback tests.

## Evidence

`timeout 60 python3 tools/test-a2-9p2000.py` → `Ran 22 tests ... OK`
on the A2-2097 fix commit (see the task report for the exact SHA).
Trusted, not exercised: conformance against a real Plan 9 / u9fs /
diode9 server or a guest client — no such peer was available host-side.
