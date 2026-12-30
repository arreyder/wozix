#!/usr/bin/env python3
"""a2tnfs -- pure-host TNFS (tnfsd protocol) client codec + minimal client (A2-2068).

    python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 ls /MNT
    python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 cat /MNT/HELLO.TXT
    python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 put local.bin /MNT/X.BIN
    python3 tools/a2tnfs.py --host 127.0.0.1 --port 16345 --retries 5 stat /MNT

Retries: on timeout the identical packet (same seq) is resent up to
--retries times; stale-seq replies are ignored. Servers should cache
the last response per seq so a resent WRITE is replayed, not re-run.

--json (also accepted after the subcommand) emits exactly one deterministic,
key-sorted JSON object on stdout, including for validation failures; progress
diagnostics go to stderr. Bounds are fail-closed before any socket datagram:
--timeout finite in 0 < timeout <= 60, --retries 0..20, --port 1..65535,
--host non-empty without whitespace/control bytes, absolute paths/mountpoints
<=255 UTF-8 bytes without NUL or '..' segments, --server <=255 UTF-8 bytes
without NUL, PUT local files are read before mounting, aggregate reads/PUT
inputs are bounded by MAX_FILE_BYTES (1 MiB), and directory listings by
MAX_DIR_ENTRIES (4096).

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
import json
import math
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
RESULT_SCHEMA = "a2tnfs-result-v1"
MAX_TIMEOUT = 60.0
MAX_RETRIES = 20
MAX_PATH_BYTES = 255
MAX_SERVER_BYTES = 255
MAX_HOST_CHARS = 253
MAX_FILE_BYTES = 1 << 20
MAX_DIR_ENTRIES = 4096


class CodecError(ValueError):
    """Malformed packet (truncated, bad seq/cmd, bad length)."""


class TnfsConfigError(ValueError):
    """Invalid local configuration/path rejected before network I/O."""


class UsageError(Exception):
    """argparse failure surfaced as a deterministic CLI usage error."""


def _int_arg(value, name, low, high):
    if isinstance(value, bool) or not isinstance(value, int):
        raise TnfsConfigError(f"{name} must be an integer")
    if not low <= value <= high:
        raise TnfsConfigError(f"{name} must be {low} to {high}")
    return value


def validate_port(port):
    return _int_arg(port, "--port", 1, 0xFFFF)


def validate_retries(retries):
    return _int_arg(retries, "--retries", 0, MAX_RETRIES)


def validate_timeout(timeout):
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)):
        raise TnfsConfigError("--timeout must be a number")
    try:
        value = float(timeout)
    except (OverflowError, ValueError):
        raise TnfsConfigError("--timeout must be a finite number") from None
    if not math.isfinite(value) or not 0 < value <= MAX_TIMEOUT:
        raise TnfsConfigError(
            f"--timeout must be positive, finite and at most {MAX_TIMEOUT:g} seconds")
    return value


def validate_host(host):
    if not isinstance(host, str) or not host:
        raise TnfsConfigError("--host must be a non-empty hostname or address")
    if len(host) > MAX_HOST_CHARS:
        raise TnfsConfigError("--host is too long")
    if any(ord(ch) < 0x21 or ord(ch) == 0x7F for ch in host):
        raise TnfsConfigError("--host contains whitespace or control characters")
    return host


def validate_server(server):
    if not isinstance(server, str):
        raise TnfsConfigError("--server must be a string")
    if "\x00" in server:
        raise TnfsConfigError("--server contains NUL")
    try:
        raw = server.encode("utf-8")
    except UnicodeEncodeError:
        raise TnfsConfigError("--server is not valid UTF-8") from None
    if len(raw) > MAX_SERVER_BYTES:
        raise TnfsConfigError(
            f"--server exceeds {MAX_SERVER_BYTES} UTF-8 bytes")
    return server


def validate_path(path, what="path"):
    if not isinstance(path, str) or not path:
        raise TnfsConfigError(f"{what} must be a non-empty path")
    if "\x00" in path:
        raise TnfsConfigError(f"{what} contains NUL")
    try:
        raw = path.encode("utf-8")
    except UnicodeEncodeError:
        raise TnfsConfigError(f"{what} is not valid UTF-8") from None
    if len(raw) > MAX_PATH_BYTES:
        raise TnfsConfigError(
            f"{what} exceeds {MAX_PATH_BYTES} UTF-8 bytes")
    if not path.startswith("/"):
        raise TnfsConfigError(f"{what} must be absolute")
    if any(part == ".." for part in path.split("/")):
        raise TnfsConfigError(f"{what} must not contain '..'")
    return path


def validate_config(host, port, timeout, retries):
    return (validate_host(host), validate_port(port),
            validate_timeout(timeout), validate_retries(retries))


class TnfsError(Exception):
    def __init__(self, code, cmd=None):
        self.code = code
        self.cmd = cmd
        super().__init__(f"tnfs error {code} ({ERR_NAMES.get(code, 'unknown')}) on cmd {cmd}")


class TnfsNetworkError(OSError):
    pass


def encode_request(seq, cmd, payload=b""):
    if isinstance(seq, bool) or not isinstance(seq, int) or not 0 <= seq <= 0xFF:
        raise CodecError(f"seq out of range: {seq!r}")
    if isinstance(cmd, bool) or not isinstance(cmd, int) or not 0 <= cmd <= 0x7F:
        raise CodecError(f"cmd out of range: {cmd!r}")
    if not isinstance(payload, (bytes, bytearray, memoryview)):
        raise CodecError("payload must be bytes-like")
    pkt = bytes([seq, cmd]) + bytes(payload)
    if len(pkt) > MAX_PACKET:
        raise CodecError(f"request too large ({len(pkt)} > {MAX_PACKET})")
    return pkt


def decode_response(data, want_seq, want_cmd):
    """Return (err, payload); raise CodecError on any framing mismatch."""
    if len(data) < 3:
        raise CodecError(f"truncated response ({len(data)} bytes)")
    if len(data) > MAX_PACKET:
        raise CodecError(f"response too large ({len(data)} > {MAX_PACKET})")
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


def _limit_arg(value, name, high):
    if isinstance(value, bool) or not isinstance(value, int) or not 1 <= value <= high:
        raise CodecError(f"{name} {value!r} out of range (1..{high})")
    return value


class TnfsFile:
    def __init__(self, client, fd, path):
        self.client, self.fd, self.path = client, fd, path
        self.closed = False

    def _check(self):
        if self.closed:
            raise TnfsError(ERR_BADF, CMD_READ)

    def read(self, n):
        self._check()
        if isinstance(n, bool) or not isinstance(n, int) or not 0 <= n <= MAX_READ:
            raise CodecError(f"read length {n!r} out of range (max {MAX_READ})")
        return self.client._call(CMD_READ, _hdr(self.client.session, self.fd) + struct.pack("<H", n))

    def read_all(self, chunk=1024, max_bytes=MAX_FILE_BYTES):
        if isinstance(chunk, bool) or not isinstance(chunk, int) or not 1 <= chunk <= MAX_READ:
            raise CodecError(f"read chunk {chunk!r} out of range (1..{MAX_READ})")
        max_bytes = _limit_arg(max_bytes, "read max_bytes", MAX_FILE_BYTES)
        out = bytearray()
        while True:
            data = self.read(chunk)
            if not data:
                return bytes(out)
            if len(out) + len(data) > max_bytes:
                raise CodecError(
                    f"read exceeds max_bytes ({max_bytes}); refusing partial data")
            out += data

    def write(self, data):
        self._check()
        if not isinstance(data, (bytes, bytearray, memoryview)):
            raise CodecError("write data must be bytes-like")
        data = bytes(data)
        if len(data) > MAX_WRITE:
            raise CodecError(f"write chunk too large ({len(data)} > {MAX_WRITE})")
        r = self.client._call(CMD_WRITE, _hdr(self.client.session, self.fd) + struct.pack("<H", len(data)) + data)
        if len(r) != 2:
            raise CodecError("short WRITE response")
        return struct.unpack("<H", r)[0]

    def seek(self, offset, whence=SEEK_SET):
        self._check()
        if isinstance(offset, bool) or not isinstance(offset, int):
            raise CodecError("seek offset must be an integer")
        if not -0x80000000 <= offset <= 0x7FFFFFFF:
            raise CodecError(f"seek offset {offset} out of i32 range")
        if isinstance(whence, bool) or not isinstance(whence, int) or whence not in (SEEK_SET, SEEK_CUR, SEEK_END):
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
        if isinstance(count, bool) or not isinstance(count, int) or not 1 <= count <= 0xFF:
            raise CodecError(f"readdir count {count!r} out of range")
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

    def readdir_all(self, count=0xFF, max_entries=MAX_DIR_ENTRIES):
        """Page READDIR until a short/empty batch (A2-2142 gap-fill).

        Servers may return at most `count` entries per call; a batch
        smaller than `count` (including empty) ends the listing. A
        server that ignores `count` and returns everything at once
        still terminates, because that batch is shorter than 255
        unless the directory truly holds >=255 entries in one packet.
        Total entries are bounded by max_entries so a hostile server
        cannot sustain full batches forever.
        """
        if isinstance(count, bool) or not isinstance(count, int) or not 1 <= count <= 0xFF:
            raise CodecError(f"readdir count {count!r} out of range")
        max_entries = _limit_arg(max_entries, "readdir max_entries", MAX_DIR_ENTRIES)
        out = []
        while True:
            batch = self.readdir(count)
            if len(out) + len(batch) > max_entries:
                raise CodecError(
                    f"directory exceeds max_entries ({max_entries})")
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
        self.host, self.port, self.timeout, self.retries = validate_config(
            host, port, timeout, retries)
        self.sock = sock if sock is not None else socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(self.timeout)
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
        per-attempt deadline; a truncated (<3 byte) or oversized packet
        fails closed with CodecError. Exhausted retries raise
        TnfsNetworkError.
        """
        if self.sock is None:
            raise TnfsNetworkError("client socket is closed")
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
                    data, _ = self.sock.recvfrom(MAX_PACKET + 1)
                except socket.timeout:
                    break
                except OSError as e:
                    last = e
                    break
                if len(data) < 3:
                    raise CodecError(f"truncated response ({len(data)} bytes)")
                if len(data) > MAX_PACKET:
                    raise CodecError(f"response too large ({len(data)} > {MAX_PACKET})")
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
        validate_server(server)
        validate_path(mountpoint, "--mountpoint")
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
        validate_path(path)
        _int_arg(mode, "open mode", 0, 0xFF)
        self._need_session()
        r = self._call(CMD_OPEN, struct.pack("<HB", self.session, mode) + _cstr(path))
        if len(r) != 2:
            raise CodecError("short OPEN response")
        return TnfsFile(self, struct.unpack("<H", r)[0], path)

    def opendir(self, path):
        validate_path(path)
        self._need_session()
        r = self._call(CMD_OPENDIR, struct.pack("<H", self.session) + _cstr(path))
        if len(r) != 2:
            raise CodecError("short OPENDIR response")
        return TnfsDir(self, struct.unpack("<H", r)[0], path)

    def listdir(self, path, count=0xFF, max_entries=MAX_DIR_ENTRIES):
        """Open dir, read all entries, close dir. Returns [(name, type, size)]."""
        validate_path(path)
        if isinstance(count, bool) or not isinstance(count, int) or not 1 <= count <= 0xFF:
            raise CodecError(f"readdir count {count!r} out of range")
        max_entries = _limit_arg(max_entries, "readdir max_entries", MAX_DIR_ENTRIES)
        with self.opendir(path) as d:
            return d.readdir_all(count, max_entries)

    def stat(self, path):
        validate_path(path)
        self._need_session()
        r = self._call(CMD_STAT, struct.pack("<H", self.session) + _cstr(path))
        if len(r) != 6:
            raise CodecError("short STAT response")
        mode, size = struct.unpack("<HI", r)
        return {"mode": mode, "size": size, "is_dir": bool(mode & 0x10)}


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise UsageError(message)


def _json_line(doc):
    return json.dumps(doc, sort_keys=True, separators=(",", ":"))


def _emit_json(doc):
    print(_json_line(doc), flush=True)


def _success_doc(a, extra):
    doc = {
        "schema": RESULT_SCHEMA,
        "ok": True,
        "status": "ok",
        "op": a.op,
        "host": a.host,
        "port": a.port,
        "timeout": a.timeout,
        "retries": a.retries,
        "server": a.server,
        "mountpoint": a.mountpoint,
    }
    doc.update(extra)
    return doc


def _config_fields(a):
    return {
        "host": a.host,
        "port": a.port,
        "timeout": a.timeout,
        "retries": a.retries,
        "server": a.server,
        "mountpoint": a.mountpoint,
    }


def _error_doc(status, message, op=None, cfg=None, **extra):
    doc = {"schema": RESULT_SCHEMA, "ok": False, "status": status,
           "error": message}
    if op is not None:
        doc["op"] = op
    if cfg is not None:
        doc.update(cfg)
    doc.update(extra)
    return doc


def _fail(json_mode, status, code, message, op=None, cfg=None, **extra):
    if json_mode:
        _emit_json(_error_doc(status, message, op=op, cfg=cfg, **extra))
    print(f"a2tnfs: {message}", file=sys.stderr, flush=True)
    return code


def _safe_umount(c):
    if c is None or c.session is None:
        return
    try:
        c.umount()
    except Exception:
        c.session = None


def _build_parser():
    p = _Parser(prog="a2tnfs", description="host TNFS client")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=DEFAULT_PORT)
    p.add_argument("--timeout", type=float, default=2.0)
    p.add_argument("--retries", type=int, default=3, help="UDP resends per request (same seq)")
    p.add_argument("--server", default="", help="tnfsd server name/path sent at mount")
    p.add_argument("--mountpoint", default="/")
    p.add_argument("--json", action="store_true",
                   help="print one deterministic JSON result object on stdout")
    sub = p.add_subparsers(dest="op", required=True, parser_class=_Parser)
    for name in ("ls", "cat", "stat"):
        s = sub.add_parser(name)
        s.add_argument("path")
        s.add_argument("--json", action="store_true", default=argparse.SUPPRESS,
                       help=argparse.SUPPRESS)
    s = sub.add_parser("put", help="write a local file (or stdin with '-') to a remote path")
    s.add_argument("local")
    s.add_argument("path")
    s.add_argument("--json", action="store_true", default=argparse.SUPPRESS,
                   help=argparse.SUPPRESS)
    return p


def main(argv=None):
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    json_requested = "--json" in raw_argv
    p = _build_parser()
    try:
        a = p.parse_args(raw_argv)
    except UsageError as e:
        return _fail(json_requested, "invalid", 2, str(e))
    json_mode = bool(getattr(a, "json", False) or json_requested)
    try:
        a.host, a.port, a.timeout, a.retries = validate_config(
            a.host, a.port, a.timeout, a.retries)
        validate_server(a.server)
        validate_path(a.mountpoint, "--mountpoint")
        validate_path(a.path, "path")
    except TnfsConfigError as e:
        return _fail(json_mode, "invalid", 2, str(e))

    put_data = None
    if a.op == "put":
        try:
            if a.local == "-":
                put_data = sys.stdin.buffer.read(MAX_FILE_BYTES + 1)
            else:
                with open(a.local, "rb") as fh:
                    put_data = fh.read(MAX_FILE_BYTES + 1)
        except OSError as e:
            if a.local == "-":
                return _fail(json_mode, "invalid", 2, f"cannot read stdin: {e}")
            return _fail(json_mode, "invalid", 2,
                         f"cannot read {a.local}: {e}")
        if len(put_data) > MAX_FILE_BYTES:
            return _fail(json_mode, "invalid", 2,
                         f"local input exceeds {MAX_FILE_BYTES} bytes")

    cfg = _config_fields(a)
    c = None
    try:
        c = TnfsClient(a.host, a.port, a.timeout, retries=a.retries)
        c.mount(a.server, a.mountpoint)
        if a.op == "ls":
            entries = sorted(c.listdir(a.path), key=lambda e: (e[0], e[1], e[2]))
            if json_mode:
                result = _success_doc(a, {
                    "path": a.path,
                    "count": len(entries),
                    "entries": [
                        {"name": name,
                         "type": "dir" if typ == TYPE_DIR else "file",
                         "size": size}
                        for name, typ, size in entries
                    ],
                })
            else:
                for name, typ, size in entries:
                    print(f"{'d' if typ == TYPE_DIR else '-'} {size:>8} {name}")
        elif a.op == "cat":
            with c.open(a.path) as f:
                payload = f.read_all()
            if json_mode:
                result = _success_doc(a, {
                    "path": a.path, "bytes": len(payload), "data_hex": payload.hex(),
                })
            else:
                sys.stdout.buffer.write(payload)
                sys.stdout.buffer.flush()
        elif a.op == "put":
            chunks = 0
            with c.open(a.path, MODE_WRITE | MODE_CREATE) as f:
                for off in list(range(0, len(put_data), 1024)) or [0]:
                    chunk = put_data[off:off + 1024]
                    if f.write(chunk) != len(chunk):
                        raise TnfsNetworkError("short write on put")
                    chunks += 1
            if json_mode:
                result = _success_doc(a, {
                    "path": a.path, "local": a.local,
                    "bytes": len(put_data), "chunks": chunks,
                })
            else:
                print(f"wrote {len(put_data)} bytes to {a.path}")
        else:
            st = c.stat(a.path)
            if json_mode:
                result = _success_doc(a, {
                    "path": a.path, "mode": st["mode"],
                    "mode_hex": f"0x{st['mode']:x}",
                    "size": st["size"], "is_dir": st["is_dir"],
                })
            else:
                print(f"mode={st['mode']:#x} size={st['size']} dir={st['is_dir']}")
        c.umount()
        if json_mode:
            _emit_json(result)
        return 0
    except TnfsError as e:
        _safe_umount(c)
        return _fail(json_mode, "tnfs_error", 1, str(e), op=a.op, cfg=cfg,
                     error_code=e.code,
                     error_name=ERR_NAMES.get(e.code, "unknown"),
                     cmd=e.cmd)
    except CodecError as e:
        _safe_umount(c)
        return _fail(json_mode, "codec_error", 3, str(e), op=a.op, cfg=cfg)
    except TnfsNetworkError as e:
        _safe_umount(c)
        return _fail(json_mode, "network_error", 3, str(e), op=a.op, cfg=cfg)
    except TnfsConfigError as e:
        _safe_umount(c)
        return _fail(json_mode, "invalid", 2, str(e))
    except OSError as e:
        _safe_umount(c)
        return _fail(json_mode, "network_error", 3, str(e), op=a.op, cfg=cfg)
    finally:
        if c is not None:
            c.close()


if __name__ == "__main__":
    sys.exit(main())
