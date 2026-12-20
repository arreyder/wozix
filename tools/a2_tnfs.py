#!/usr/bin/env python3
"""a2_tnfs -- minimal strict socket-free TNFS host reference (A2-2170).

Trunk-first facade over the folded TNFS constants/codec in tools/a2tnfs.py
(A2-2068/A2-2112/A2-2142).  It re-exports the shared constants/errors and
adds a strict, exact-length message codec for the requested subset:

    MOUNT (0x00), UMOUNT (0x11), OPEN (0x01), READ (0x03), CLOSE (0x02),
    STAT (0x10)

plus an in-memory fake file server and an in-process loopback client.
No sockets, threads, devices, files or CLI are used or exposed.  The
canonical socket/UDP client in tools/a2tnfs.py is intentionally not
re-exported; see docs/architecture/a2-tnfs.md.
"""
from __future__ import annotations

import importlib.util
import sys
import os
import struct
from dataclasses import dataclass

__all__ = [
    "CodecError", "TnfsError", "TnfsNetworkError",
    "CMD_MOUNT", "CMD_OPEN", "CMD_CLOSE", "CMD_READ", "CMD_WRITE",
    "CMD_LSEEK", "CMD_TELL", "CMD_OPENDIR", "CMD_READDIR", "CMD_CLOSEDIR",
    "CMD_STAT", "CMD_UMOUNT", "RES_FLAG",
    "ERR_GENERIC", "ERR_NOENT", "ERR_BADF", "ERR_INVAL", "ERR_EXIST",
    "ERR_NAMES", "MODE_READ", "MODE_WRITE", "MODE_CREATE", "MODE_APPEND",
    "SEEK_SET", "SEEK_CUR", "SEEK_END", "TYPE_FILE", "TYPE_DIR",
    "MAX_PACKET", "MAX_WRITE", "MAX_READ", "DEFAULT_PORT",
    "SUPPORTED_COMMANDS", "COMMAND_NAMES", "TnfsRequest", "TnfsStat",
    "encode_request", "decode_request", "encode_response", "decode_response",
    "encode_mount_request", "decode_mount_response",
    "encode_umount_request", "decode_umount_response",
    "encode_open_request", "decode_open_response",
    "encode_read_request", "decode_read_response",
    "encode_close_request", "decode_close_response",
    "encode_stat_request", "decode_stat_response",
    "InMemoryTnfsServer", "FakeTnfsServer", "LoopbackTnfsClient",
]

_IMPL_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          "a2tnfs.py")
_spec = importlib.util.spec_from_file_location("_a2tnfs_impl", _IMPL_PATH)
if _spec is None or _spec.loader is None:
    raise ImportError(f"cannot load TNFS implementation at {_IMPL_PATH}")
_impl = importlib.util.module_from_spec(_spec)
sys.modules[_spec.name] = _impl
_spec.loader.exec_module(_impl)

CodecError = _impl.CodecError
TnfsError = _impl.TnfsError
TnfsNetworkError = _impl.TnfsNetworkError
CMD_MOUNT = _impl.CMD_MOUNT
CMD_OPEN = _impl.CMD_OPEN
CMD_CLOSE = _impl.CMD_CLOSE
CMD_READ = _impl.CMD_READ
CMD_WRITE = _impl.CMD_WRITE
CMD_LSEEK = _impl.CMD_LSEEK
CMD_TELL = _impl.CMD_TELL
CMD_OPENDIR = _impl.CMD_OPENDIR
CMD_READDIR = _impl.CMD_READDIR
CMD_CLOSEDIR = _impl.CMD_CLOSEDIR
CMD_STAT = _impl.CMD_STAT
CMD_UMOUNT = _impl.CMD_UMOUNT
RES_FLAG = _impl.RES_FLAG
ERR_GENERIC = _impl.ERR_GENERIC
ERR_NOENT = _impl.ERR_NOENT
ERR_BADF = _impl.ERR_BADF
ERR_INVAL = _impl.ERR_INVAL
ERR_EXIST = _impl.ERR_EXIST
ERR_NAMES = _impl.ERR_NAMES
MODE_READ = _impl.MODE_READ
MODE_WRITE = _impl.MODE_WRITE
MODE_CREATE = _impl.MODE_CREATE
MODE_APPEND = _impl.MODE_APPEND
SEEK_SET = _impl.SEEK_SET
SEEK_CUR = _impl.SEEK_CUR
SEEK_END = _impl.SEEK_END
TYPE_FILE = _impl.TYPE_FILE
TYPE_DIR = _impl.TYPE_DIR
MAX_PACKET = _impl.MAX_PACKET
MAX_WRITE = _impl.MAX_WRITE
MAX_READ = _impl.MAX_READ
DEFAULT_PORT = _impl.DEFAULT_PORT

SUPPORTED_COMMANDS = frozenset({
    CMD_MOUNT, CMD_UMOUNT, CMD_OPEN, CMD_READ, CMD_CLOSE, CMD_STAT,
})
COMMAND_NAMES = {
    CMD_MOUNT: "MOUNT", CMD_UMOUNT: "UMOUNT", CMD_OPEN: "OPEN",
    CMD_READ: "READ", CMD_CLOSE: "CLOSE", CMD_STAT: "STAT",
}


@dataclass(frozen=True)
class TnfsRequest:
    seq: int
    cmd: int
    server: str | None = None
    mountpoint: str | None = None
    session: int | None = None
    mode: int | None = None
    path: str | None = None
    fd: int | None = None
    count: int | None = None

    @property
    def cmd_name(self):
        return COMMAND_NAMES[self.cmd]


@dataclass(frozen=True)
class TnfsStat:
    mode: int
    size: int

    @property
    def is_dir(self):
        return bool(self.mode & 0x10)


def _int_in_range(value, low, high, name):
    if isinstance(value, bool) or not isinstance(value, int) \
            or not low <= value <= high:
        raise CodecError(f"{name} out of range: {value!r}")
    return value


def _as_bytes(value, name):
    if not isinstance(value, (bytes, bytearray, memoryview)):
        raise CodecError(f"{name} must be bytes-like")
    return bytes(value)


def _cstr(value, name):
    if isinstance(value, str):
        raw = value.encode("utf-8")
    elif isinstance(value, (bytes, bytearray, memoryview)):
        raw = bytes(value)
        try:
            raw.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise CodecError(f"{name} is not valid UTF-8") from exc
    else:
        raise CodecError(f"{name} must be str or bytes")
    if b"\x00" in raw:
        raise CodecError(f"NUL in TNFS {name}")
    if len(raw) + 1 > MAX_PACKET - 2:
        raise CodecError(f"TNFS {name} too long")
    return raw + b"\x00"


def _read_cstr(payload, offset, name):
    end = payload.find(b"\x00", offset)
    if end < 0:
        raise CodecError(f"unterminated TNFS {name}")
    raw = payload[offset:end]
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise CodecError(f"invalid UTF-8 in TNFS {name}") from exc
    return text, end + 1


def encode_request(seq, cmd, payload=b""):
    seq = _int_in_range(seq, 0, 0xFF, "seq")
    cmd = _int_in_range(cmd, 0, 0x7F, "cmd")
    if cmd not in SUPPORTED_COMMANDS:
        raise CodecError(f"unsupported TNFS command {cmd:#x}")
    payload = _as_bytes(payload, "payload")
    if 2 + len(payload) > MAX_PACKET:
        raise CodecError(
            f"request size {2 + len(payload)} exceeds MAX_PACKET {MAX_PACKET}")
    return _impl.encode_request(seq, cmd, payload)


def decode_request(raw):
    raw = _as_bytes(raw, "request")
    if len(raw) < 2:
        raise CodecError(f"truncated request ({len(raw)} bytes)")
    if len(raw) > MAX_PACKET:
        raise CodecError(
            f"request size {len(raw)} exceeds MAX_PACKET {MAX_PACKET}")
    seq, cmd, payload = raw[0], raw[1], raw[2:]
    if cmd not in SUPPORTED_COMMANDS:
        raise CodecError(f"unsupported TNFS command {cmd:#x}")
    if cmd == CMD_MOUNT:
        server, off = _read_cstr(payload, 0, "server")
        mountpoint, off = _read_cstr(payload, off, "mountpoint")
        if off != len(payload):
            raise CodecError("trailing bytes in MOUNT request")
        return TnfsRequest(seq, cmd, server=server, mountpoint=mountpoint)
    if cmd == CMD_UMOUNT:
        if len(payload) != 2:
            raise CodecError(f"UMOUNT payload length {len(payload)} != 2")
        (session,) = struct.unpack("<H", payload)
        return TnfsRequest(seq, cmd, session=session)
    if cmd == CMD_OPEN:
        if len(payload) < 4:
            raise CodecError("truncated OPEN request")
        session, mode = struct.unpack_from("<HB", payload, 0)
        path, off = _read_cstr(payload, 3, "path")
        if off != len(payload):
            raise CodecError("trailing bytes in OPEN request")
        return TnfsRequest(seq, cmd, session=session, mode=mode, path=path)
    if cmd == CMD_READ:
        if len(payload) != 6:
            raise CodecError(f"READ payload length {len(payload)} != 6")
        session, fd, count = struct.unpack("<HHH", payload)
        if count > MAX_READ:
            raise CodecError(
                f"READ count {count} exceeds MAX_READ {MAX_READ}")
        return TnfsRequest(seq, cmd, session=session, fd=fd, count=count)
    if cmd == CMD_CLOSE:
        if len(payload) != 4:
            raise CodecError(f"CLOSE payload length {len(payload)} != 4")
        session, fd = struct.unpack("<HH", payload)
        return TnfsRequest(seq, cmd, session=session, fd=fd)
    if cmd == CMD_STAT:
        if len(payload) < 3:
            raise CodecError("truncated STAT request")
        (session,) = struct.unpack_from("<H", payload, 0)
        path, off = _read_cstr(payload, 2, "path")
        if off != len(payload):
            raise CodecError("trailing bytes in STAT request")
        return TnfsRequest(seq, cmd, session=session, path=path)
    raise AssertionError("unreachable")


def encode_response(seq, cmd, err=0, payload=b""):
    seq = _int_in_range(seq, 0, 0xFF, "seq")
    cmd = _int_in_range(cmd, 0, 0x7F, "cmd")
    if cmd not in SUPPORTED_COMMANDS:
        raise CodecError(f"unsupported TNFS command {cmd:#x}")
    err = _int_in_range(err, -128, 127, "err")
    payload = _as_bytes(payload, "payload")
    if 3 + len(payload) > MAX_PACKET:
        raise CodecError(
            f"response size {3 + len(payload)} exceeds MAX_PACKET {MAX_PACKET}")
    return bytes([seq, cmd | RES_FLAG, err & 0xFF]) + payload


def decode_response(data, want_seq, want_cmd):
    data = _as_bytes(data, "response")
    want_seq = _int_in_range(want_seq, 0, 0xFF, "want_seq")
    want_cmd = _int_in_range(want_cmd, 0, 0x7F, "want_cmd")
    if want_cmd not in SUPPORTED_COMMANDS:
        raise CodecError(f"unsupported TNFS command {want_cmd:#x}")
    if len(data) < 3:
        raise CodecError(f"truncated response ({len(data)} bytes)")
    if len(data) > MAX_PACKET:
        raise CodecError(
            f"response size {len(data)} exceeds MAX_PACKET {MAX_PACKET}")
    return _impl.decode_response(data, want_seq, want_cmd)


def _success_payload(data, seq, cmd):
    err, body = decode_response(data, seq, cmd)
    if err != 0:
        raise TnfsError(err, cmd)
    return body


def encode_mount_request(seq, server, mountpoint):
    return encode_request(
        seq, CMD_MOUNT, _cstr(server, "server") + _cstr(mountpoint, "mountpoint"))


def decode_mount_response(data, want_seq):
    body = _success_payload(data, want_seq, CMD_MOUNT)
    if len(body) != 2:
        raise CodecError(f"MOUNT response payload {len(body)} != 2")
    return struct.unpack("<H", body)[0]


def encode_umount_request(seq, session):
    session = _int_in_range(session, 0, 0xFFFF, "session")
    return encode_request(seq, CMD_UMOUNT, struct.pack("<H", session))


def decode_umount_response(data, want_seq):
    body = _success_payload(data, want_seq, CMD_UMOUNT)
    if body:
        raise CodecError(f"UMOUNT response payload {len(body)} != 0")
    return None


def encode_open_request(seq, session, mode, path):
    session = _int_in_range(session, 0, 0xFFFF, "session")
    mode = _int_in_range(mode, 0, 0xFF, "mode")
    payload = struct.pack("<HB", session, mode) + _cstr(path, "path")
    return encode_request(seq, CMD_OPEN, payload)


def decode_open_response(data, want_seq):
    body = _success_payload(data, want_seq, CMD_OPEN)
    if len(body) != 2:
        raise CodecError(f"OPEN response payload {len(body)} != 2")
    return struct.unpack("<H", body)[0]


def encode_read_request(seq, session, fd, count):
    session = _int_in_range(session, 0, 0xFFFF, "session")
    fd = _int_in_range(fd, 0, 0xFFFF, "fd")
    count = _int_in_range(count, 0, MAX_READ, "count")
    return encode_request(
        seq, CMD_READ, struct.pack("<HHH", session, fd, count))


def decode_read_response(data, want_seq, count=None):
    if count is not None:
        count = _int_in_range(count, 0, MAX_READ, "count")
    body = _success_payload(data, want_seq, CMD_READ)
    if len(body) > MAX_READ:
        raise CodecError(
            f"READ response {len(body)} bytes exceeds MAX_READ {MAX_READ}")
    if count is not None and len(body) > count:
        raise CodecError(
            f"READ response {len(body)} bytes exceeds requested {count}")
    return body


def encode_close_request(seq, session, fd):
    session = _int_in_range(session, 0, 0xFFFF, "session")
    fd = _int_in_range(fd, 0, 0xFFFF, "fd")
    return encode_request(seq, CMD_CLOSE, struct.pack("<HH", session, fd))


def decode_close_response(data, want_seq):
    body = _success_payload(data, want_seq, CMD_CLOSE)
    if body:
        raise CodecError(f"CLOSE response payload {len(body)} != 0")
    return None


def encode_stat_request(seq, session, path):
    session = _int_in_range(session, 0, 0xFFFF, "session")
    return encode_request(seq, CMD_STAT, struct.pack("<H", session) + _cstr(path, "path"))


def decode_stat_response(data, want_seq):
    body = _success_payload(data, want_seq, CMD_STAT)
    if len(body) != 6:
        raise CodecError(f"STAT response payload {len(body)} != 6")
    mode, size = struct.unpack("<HI", body)
    return TnfsStat(mode=mode, size=size)


class InMemoryTnfsServer:
    """Pure in-memory fake TNFS server (no sockets, threads or disk).

    Supports MOUNT/UMOUNT/OPEN/READ/CLOSE/STAT on a seeded dict/set
    filesystem.  OPEN is read-only (MODE_READ); WRITE/CREATE/APPEND are
    outside this minimal reference and return ERR_INVAL.  Malformed or
    unsupported requests raise CodecError before any state mutation.
    """

    def __init__(self):
        self.files: dict[str, bytearray] = {}
        self.dirs: set[str] = {"/"}
        self.sessions: dict[int, tuple[str, str]] = {}
        self.open_fds: dict[int, tuple[int, str, int]] = {}
        self.next_session = 1
        self.next_fd = 1

    @staticmethod
    def _norm(path):
        if not isinstance(path, str) or not path or "\x00" in path:
            raise ValueError(f"invalid TNFS path: {path!r}")
        if not path.startswith("/"):
            path = "/" + path
        parts = [part for part in path.split("/") if part]
        return "/" + "/".join(parts)

    def add_dir(self, path):
        path = self._norm(path)
        if path in self.files:
            raise ValueError(f"path is a file: {path}")
        parts = [part for part in path.strip("/").split("/") if part]
        cur = ""
        for part in parts:
            cur += "/" + part
            if cur in self.files:
                raise ValueError(f"path is a file: {cur}")
            self.dirs.add(cur)
        self.dirs.add("/")
        return None

    def add_file(self, path, data):
        path = self._norm(path)
        if path == "/":
            raise ValueError("cannot add a file at /")
        if path in self.dirs:
            raise ValueError(f"path is a directory: {path}")
        if not isinstance(data, (bytes, bytearray, memoryview)):
            raise ValueError("file data must be bytes-like")
        parent = path.rsplit("/", 1)[0] or "/"
        self.add_dir(parent)
        self.files[path] = bytearray(bytes(data))
        return None

    def read_file(self, path):
        return bytes(self.files[self._norm(path)])

    def _alloc_session(self):
        for _ in range(0xFFFF):
            sid = self.next_session
            self.next_session = (self.next_session % 0xFFFF) + 1
            if sid not in self.sessions:
                return sid
        raise RuntimeError("TNFS session table full")

    def _alloc_fd(self):
        for _ in range(0xFFFF):
            fd = self.next_fd
            self.next_fd = (self.next_fd % 0xFFFF) + 1
            if fd not in self.open_fds:
                return fd
        raise RuntimeError("TNFS fd table full")

    @staticmethod
    def _err(req, code):
        return encode_response(req.seq, req.cmd, code)

    @staticmethod
    def _ok(req, payload=b""):
        return encode_response(req.seq, req.cmd, 0, payload)

    def handle(self, raw):
        req = decode_request(raw)
        if req.cmd == CMD_MOUNT:
            sid = self._alloc_session()
            self.sessions[sid] = (req.server, req.mountpoint)
            return self._ok(req, struct.pack("<H", sid))
        if req.cmd == CMD_UMOUNT:
            if req.session not in self.sessions:
                return self._err(req, ERR_INVAL)
            del self.sessions[req.session]
            for fd in [fd for fd, (sid, _, _) in self.open_fds.items()
                       if sid == req.session]:
                del self.open_fds[fd]
            return self._ok(req)
        if req.session not in self.sessions:
            return self._err(req, ERR_INVAL)
        if req.cmd == CMD_OPEN:
            if req.mode != MODE_READ:
                return self._err(req, ERR_INVAL)
            try:
                path = self._norm(req.path)
            except ValueError:
                return self._err(req, ERR_INVAL)
            if path in self.dirs:
                return self._err(req, ERR_INVAL)
            if path not in self.files:
                return self._err(req, ERR_NOENT)
            fd = self._alloc_fd()
            self.open_fds[fd] = (req.session, path, 0)
            return self._ok(req, struct.pack("<H", fd))
        if req.cmd == CMD_READ:
            entry = self.open_fds.get(req.fd)
            if entry is None or entry[0] != req.session:
                return self._err(req, ERR_BADF)
            sid, path, pos = entry
            data = bytes(self.files[path][pos:pos + req.count])
            self.open_fds[req.fd] = (sid, path, pos + len(data))
            return self._ok(req, data)
        if req.cmd == CMD_CLOSE:
            entry = self.open_fds.get(req.fd)
            if entry is None or entry[0] != req.session:
                return self._err(req, ERR_BADF)
            del self.open_fds[req.fd]
            return self._ok(req)
        if req.cmd == CMD_STAT:
            try:
                path = self._norm(req.path)
            except ValueError:
                return self._err(req, ERR_INVAL)
            if path in self.dirs:
                return self._ok(req, struct.pack("<HI", 0x10, 0))
            if path in self.files:
                return self._ok(
                    req, struct.pack("<HI", 0, len(self.files[path])))
            return self._err(req, ERR_NOENT)
        raise AssertionError("unreachable")


FakeTnfsServer = InMemoryTnfsServer


class LoopbackTnfsClient:
    """In-process TNFS client talking directly to InMemoryTnfsServer."""

    def __init__(self, server):
        if not isinstance(server, InMemoryTnfsServer):
            raise TypeError("server must be an InMemoryTnfsServer")
        self.server = server
        self.seq = 0
        self.session = None

    def _next_seq(self):
        seq = self.seq
        self.seq = (self.seq + 1) & 0xFF
        return seq

    def _need_session(self, cmd):
        if self.session is None:
            raise TnfsError(ERR_INVAL, cmd)
        return self.session

    def mount(self, server="", mountpoint="/"):
        seq = self._next_seq()
        reply = self.server.handle(encode_mount_request(seq, server, mountpoint))
        self.session = decode_mount_response(reply, seq)
        return self.session

    def umount(self):
        session = self._need_session(CMD_UMOUNT)
        seq = self._next_seq()
        reply = self.server.handle(encode_umount_request(seq, session))
        decode_umount_response(reply, seq)
        self.session = None
        return None

    def open(self, path, mode=MODE_READ):
        session = self._need_session(CMD_OPEN)
        seq = self._next_seq()
        reply = self.server.handle(encode_open_request(seq, session, mode, path))
        return decode_open_response(reply, seq)

    def read(self, fd, count):
        session = self._need_session(CMD_READ)
        seq = self._next_seq()
        reply = self.server.handle(encode_read_request(seq, session, fd, count))
        return decode_read_response(reply, seq, count)

    def close(self, fd):
        session = self._need_session(CMD_CLOSE)
        seq = self._next_seq()
        reply = self.server.handle(encode_close_request(seq, session, fd))
        decode_close_response(reply, seq)
        return None

    def stat(self, path):
        session = self._need_session(CMD_STAT)
        seq = self._next_seq()
        reply = self.server.handle(encode_stat_request(seq, session, path))
        return decode_stat_response(reply, seq)
