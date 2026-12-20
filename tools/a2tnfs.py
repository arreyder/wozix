#!/usr/bin/env python3
"""a2tnfs -- pure-host TNFS (tnfsd protocol) client codec + minimal client (A2-2068).

    python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 ls /MNT
    python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 cat /MNT/HELLO.TXT
    python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 put local.bin /MNT/X.BIN
    python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 --retries 5 stat /MNT

Retries: on timeout the identical packet (same seq) is resent up to
--retries times; stale-seq replies are ignored. Servers should cache
the last response per seq so a resent WRITE is replayed, not re-run.

TNFS is the UDP filesystem protocol spoken by FujiNet tnfsd servers
(conventionally port 16345). This module is host-only: it never boots a
guest and, in the test suite, talks only to an in-process fake tnfsd on
127.0.0.1. Wire format implemented here (FujiNet tnfs command numbering):

  request : [seq u8][cmd u8][payload...]
  response: [seq u8][cmd|0x80 u8][err i8][payload...]   err == 0 is success

  cmd  payload (requests)                                payload (responses)
  0x00 MOUNT   server\\0 mountpoint\\0                    session u16le
  0x01 OPEN    session u16le mode u8 path\\0              fd u16le
  0x02 CLOSE   session u16le fd u16le                    -
  0x03 READ    session u16le fd u16le len u16le          data...
  0x04 WRITE   session u16le fd u16le len u16le data     bytes-written u16le
  0x05 LSEEK   session u16le fd u16le off i32le whence   pos u32le
  0x06 TELL    session u16le fd u16le                    pos u32le
  0x07 OPENDIR session u16le path\\0                      dirid u16le
  0x08 READDIR session u16le dirid u16le count u8        entries...
  0x09 CLOSEDIR session u16le dirid u16le                -
  0x10 STAT    session u16le path\\0                      mode u16le size u32le
  0x11 UMOUNT  session u16le                             -

READDIR entry: [type u8 'F'/'D'][size u32le][name\\0]. Open modes:
READ=1 WRITE=2 CREATE=4 APPEND=8 (WRITE implies truncate-or-create in the
fake server; CREATE makes a missing file). Errors are negative errno-like
codes carried in the response err byte.

Exit: 0 ok, 1 server/tnfs error, 2 usage, 3 network or malformed packet.
"""
import argparse
import socket
import struct
import sys
import time

CMD_MOUNT = 0x00
CMD_OPEN = 0x01
CMD_CLOSE = 0x02
CMD_READ = 0x03
CMD_WRITE = 0x04
CMD_LSEEK = 0x05
CMD_TELL = 0x06
CMD_OPENDIR = 0x07
CMD_READDIR = 0x08
CMD_CLOSEDIR = 0x09
CMD_STAT = 0x10
CMD_UMOUNT = 0x11
RES_FLAG = 0x80

ERR_GENERIC = -1
ERR_NOENT = -2
ERR_BADF = -3
ERR_INVAL = -4
ERR_EXIST = -5
ERR_NAMES = {0: "ok", ERR_GENERIC: "generic", ERR_NOENT: "noent",
             ERR_BADF: "badf", ERR_INVAL: "inval", ERR_EXIST: "exist"}

MODE_READ, MODE_WRITE, MODE_CREATE, MODE_APPEND = 1, 2, 4, 8
SEEK_SET, SEEK_CUR, SEEK_END = 0, 1, 2
TYPE_FILE, TYPE_DIR = ord("F"), ord("D")
MAX_PACKET = 4096
DEFAULT_PORT = 16345
# A2-2142 gap-fill: request = [seq][cmd][session u16][fd u16][len u16]
# + data; response = [seq][cmd|0x80][err] + data. Chunks whose packet
# would exceed MAX_PACKET fail closed locally instead of truncating
# silently at a peer's recv buffer.
MAX_WRITE = MAX_PACKET - 8
MAX_READ = MAX_PACKET - 3


class CodecError(ValueError):
    """Malformed packet (truncated, bad seq/cmd, bad length)."""


class TnfsError(Exception):
    def __init__(self, code, cmd=None):
        self.code = code
        self.cmd = cmd
        super().__init__(f"tnfs error {code} ({ERR_NAMES.get(code, 'unknown')}) on cmd {cmd}")


class TnfsNetworkError(OSError):
    pass


def encode_request(seq, cmd, payload=b""):
    if not 0 <= seq <= 0xFF or not 0 <= cmd <= 0x7F:
        raise CodecError(f"seq/cmd out of range: {seq}/{cmd}")
    return bytes([seq, cmd]) + bytes(payload)


def decode_response(data, want_seq, want_cmd):
    """Return (err, payload); raise CodecError on any framing mismatch."""
    if len(data) < 3:
        raise CodecError(f"truncated response ({len(data)} bytes)")
    seq, cmd, err = data[0], data[1], struct.unpack("b", data[2:3])[0]
    if seq != want_seq:
        raise CodecError(f"seq mismatch: got {seq}, want {want_seq}")
    if cmd != (want_cmd | RES_FLAG):
        raise CodecError(f"cmd mismatch: got {cmd:#x}, want {want_cmd | RES_FLAG:#x}")
    return err, bytes(data[3:])


def _cstr(s):
    b = s.encode("utf-8") if isinstance(s, str) else bytes(s)
    if b"\x00" in b:
        raise CodecError("NUL in TNFS string")
    return b + b"\x00"


def _read_cstr(buf, off):
    end = buf.find(b"\x00", off)
    if end < 0:
        raise CodecError("unterminated string in packet")
    return bytes(buf[off:end]), end + 1


def _hdr(session, ident):
    return struct.pack("<HH", session, ident)


class TnfsFile:
    def __init__(self, client, fd, path):
        self.client, self.fd, self.path = client, fd, path
        self.closed = False

    def _check(self):
        if self.closed:
            raise TnfsError(ERR_BADF, CMD_READ)

    def read(self, n):
        self._check()
        if n < 0 or n > MAX_READ:
            raise CodecError(f"read length {n} out of range (max {MAX_READ})")
        return self.client._call(CMD_READ, _hdr(self.client.session, self.fd) + struct.pack("<H", n))

    def read_all(self, chunk=1024):
        out = bytearray()
        while True:
            data = self.read(chunk)
            if not data:
                return bytes(out)
            out += data

    def write(self, data):
        self._check()
        data = bytes(data)
        if len(data) > MAX_WRITE:
            raise CodecError(f"write chunk too large ({len(data)} > {MAX_WRITE})")
        r = self.client._call(CMD_WRITE, _hdr(self.client.session, self.fd) + struct.pack("<H", len(data)) + data)
        if len(r) != 2:
            raise CodecError("short WRITE response")
        return struct.unpack("<H", r)[0]

    def seek(self, offset, whence=SEEK_SET):
        self._check()
        if whence not in (SEEK_SET, SEEK_CUR, SEEK_END):
            raise CodecError(f"bad whence {whence}")
        r = self.client._call(CMD_LSEEK, _hdr(self.client.session, self.fd) + struct.pack("<iB", offset, whence))
        if len(r) != 4:
            raise CodecError("short LSEEK response")
        return struct.unpack("<I", r)[0]

    def tell(self):
        self._check()
        r = self.client._call(CMD_TELL, _hdr(self.client.session, self.fd))
        if len(r) != 4:
            raise CodecError("short TELL response")
        return struct.unpack("<I", r)[0]

    def close(self):
        if not self.closed:
            self.closed = True
            self.client._call(CMD_CLOSE, _hdr(self.client.session, self.fd))

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.close()


class TnfsDir:
    def __init__(self, client, dirid, path):
        self.client, self.dirid, self.path = client, dirid, path
        self.closed = False

    def readdir(self, count=0xFF):
        if self.closed:
            raise TnfsError(ERR_BADF, CMD_READDIR)
        body = self.client._call(CMD_READDIR, _hdr(self.client.session, self.dirid) + bytes([count]))
        entries, off = [], 0
        while off < len(body):
            if off + 5 > len(body):
                raise CodecError("truncated READDIR entry")
            typ = body[off]
            size = struct.unpack_from("<I", body, off + 1)[0]
            name, off = _read_cstr(body, off + 5)
            entries.append((name.decode("utf-8", "replace"), typ, size))
        return entries

    def readdir_all(self, count=0xFF):
        """Page READDIR until a short/empty batch (A2-2142 gap-fill).

        Servers may return at most `count` entries per call; a batch
        smaller than `count` (including empty) ends the listing. A
        server that ignores `count` and returns everything at once
        still terminates, because that batch is shorter than 255
        unless the directory truly holds >=255 entries in one packet.
        """
        if not 1 <= count <= 0xFF:
            raise CodecError(f"readdir count {count} out of range")
        out = []
        while True:
            batch = self.readdir(count)
            out += batch
            if len(batch) < count:
                return out

    def close(self):
        if not self.closed:
            self.closed = True
            self.client._call(CMD_CLOSEDIR, _hdr(self.client.session, self.dirid))

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.close()


class TnfsClient:
    def __init__(self, host="127.0.0.1", port=DEFAULT_PORT, timeout=2.0, sock=None, retries=3):
        self.host, self.port, self.timeout = host, port, timeout
        self.retries = max(0, int(retries))
        self.sock = sock or socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(timeout)
        self.seq = 0
        self.session = None

    def close(self):
        if self.sock is not None:
            self.sock.close()
            self.sock = None

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.close()

    def _call(self, cmd, payload=b""):
        """One request/response exchange with UDP-loss retries.

        A timeout resends the identical packet (same seq), so a seq-aware
        server can replay its cached response instead of re-executing --
        this matters for WRITE, where naive re-execution would append
        twice. Packets with a stale seq/cmd are ignored until the
        per-attempt deadline; a truncated (<3 byte) packet fails closed
        with CodecError. Exhausted retries raise TnfsNetworkError.
        """
        seq = self.seq
        self.seq = (self.seq + 1) & 0xFF
        pkt = encode_request(seq, cmd, payload)
        last = None
        for _attempt in range(self.retries + 1):
            try:
                self.sock.sendto(pkt, (self.host, self.port))
            except OSError as e:
                last = e
                continue
            deadline = time.monotonic() + self.timeout
            while True:
                remain = deadline - time.monotonic()
                if remain <= 0:
                    break
                self.sock.settimeout(remain)
                try:
                    data, _ = self.sock.recvfrom(MAX_PACKET)
                except socket.timeout:
                    break
                except OSError as e:
                    last = e
                    break
                if len(data) < 3:
                    raise CodecError(f"truncated response ({len(data)} bytes)")
                if data[0] != seq or data[1] != (cmd | RES_FLAG):
                    continue  # stale/duplicate from an earlier exchange
                err, body = decode_response(data, seq, cmd)
                self.sock.settimeout(self.timeout)
                if err != 0:
                    raise TnfsError(err, cmd)
                return body
        self.sock.settimeout(self.timeout)
        raise TnfsNetworkError(f"no response to cmd {cmd} after {self.retries + 1} attempt(s): {last}")

    def _need_session(self):
        if self.session is None:
            raise TnfsError(ERR_INVAL, None)

    def mount(self, server, mountpoint):
        r = self._call(CMD_MOUNT, _cstr(server) + _cstr(mountpoint))
        if len(r) != 2:
            raise CodecError("short MOUNT response")
        self.session = struct.unpack("<H", r)[0]
        return self.session

    def umount(self):
        self._need_session()
        try:
            self._call(CMD_UMOUNT, struct.pack("<H", self.session))
        finally:
            self.session = None

    def open(self, path, mode=MODE_READ):
        self._need_session()
        r = self._call(CMD_OPEN, struct.pack("<HB", self.session, mode) + _cstr(path))
        if len(r) != 2:
            raise CodecError("short OPEN response")
        return TnfsFile(self, struct.unpack("<H", r)[0], path)

    def opendir(self, path):
        self._need_session()
        r = self._call(CMD_OPENDIR, struct.pack("<H", self.session) + _cstr(path))
        if len(r) != 2:
            raise CodecError("short OPENDIR response")
        return TnfsDir(self, struct.unpack("<H", r)[0], path)

    def listdir(self, path, count=0xFF):
        """Open dir, read all entries, close dir. Returns [(name, type, size)]."""
        with self.opendir(path) as d:
            return d.readdir_all(count)

    def stat(self, path):
        self._need_session()
        r = self._call(CMD_STAT, struct.pack("<H", self.session) + _cstr(path))
        if len(r) != 6:
            raise CodecError("short STAT response")
        mode, size = struct.unpack("<HI", r)
        return {"mode": mode, "size": size, "is_dir": bool(mode & 0x10)}


def main(argv=None):
    p = argparse.ArgumentParser(prog="a2tnfs", description="host TNFS client")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=DEFAULT_PORT)
    p.add_argument("--timeout", type=float, default=2.0)
    p.add_argument("--retries", type=int, default=3, help="UDP resends per request (same seq)")
    p.add_argument("--server", default="", help="tnfsd server name/path sent at mount")
    p.add_argument("--mountpoint", default="/")
    sub = p.add_subparsers(dest="op", required=True)
    for name in ("ls", "cat", "stat"):
        s = sub.add_parser(name)
        s.add_argument("path")
    s = sub.add_parser("put", help="write a local file (or stdin with '-') to a remote path")
    s.add_argument("local")
    s.add_argument("path")
    a = p.parse_args(argv)
    c = TnfsClient(a.host, a.port, a.timeout, retries=a.retries)
    try:
        c.mount(a.server, a.mountpoint)
        if a.op == "ls":
            for name, typ, size in c.listdir(a.path):
                print(f"{'d' if typ == TYPE_DIR else '-'} {size:>8} {name}")
        elif a.op == "cat":
            with c.open(a.path) as f:
                sys.stdout.buffer.write(f.read_all())
        elif a.op == "put":
            data = sys.stdin.buffer.read() if a.local == "-" else open(a.local, "rb").read()
            with c.open(a.path, MODE_WRITE | MODE_CREATE) as f:
                for off in range(0, len(data), 1024) or [0]:
                    chunk = data[off:off + 1024]
                    if chunk and f.write(chunk) != len(chunk):
                        raise TnfsNetworkError("short write on put")
            print(f"wrote {len(data)} bytes to {a.path}")
        else:
            st = c.stat(a.path)
            print(f"mode={st['mode']:#x} size={st['size']} dir={st['is_dir']}")
        c.umount()
        return 0
    except TnfsError as e:
        print(f"a2tnfs: {e}", file=sys.stderr)
        return 1
    except (CodecError, TnfsNetworkError) as e:
        print(f"a2tnfs: {e}", file=sys.stderr)
        return 3
    finally:
        c.close()


if __name__ == "__main__":
    sys.exit(main())
