# a2tnfs — host TNFS client (FujiNet tnfsd)

Pure-host TNFS (tnfsd protocol) client codec + minimal client in
`tools/a2tnfs.py` (landed A2-2068/A2-2112; gap-fill A2-2142). It never
boots a guest and never touches hardware. Conventional tnfsd port is
16345/UDP. The minimal strict socket-free facade and 17-test oracle added
by A2-2170 are in
[architecture/a2-tnfs.md](architecture/a2-tnfs.md) (`tools/a2_tnfs.py`,
`tools/test-a2_tnfs.py`).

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
