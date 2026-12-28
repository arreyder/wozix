#!/usr/bin/env python3
"""Host-side 9P2000 codec + minimal in-memory/loopback file server.

Pure-host library for Apple II Lab experiments (A2-2082). Implements the
wire format from Plan 9's 9P2000 protocol (little-endian):

    size[4] type[1] tag[2] payload...

Strings are length-prefixed (2 bytes, no NUL). Qids are 13 bytes
(type[1] vers[4] path[8]). Stats follow the Rstat/Twstat layout.

Scope: Tversion/Rversion, Tattach/Rattach, Twalk/Rwalk, Topen/Ropen,
Tcreate/Rcreate, Tread/Rread, Twrite/Rwrite, Tclunk/Rclunk,
Tremove/Rremove, Tstat/Rstat, Twstat/Rwstat, Tflush/Rflush, Rerror.
The codec enforces the 9P2000 message-size ceiling (MAX_MSG) and the
in-memory server/client enforce negotiated msize limits (MIN_MSIZE..MAX_MSG).

Wozix VFS mapping design: docs/architecture/9p2000-wozix-vfs-mapping.md.

The server is in-memory only (a small directory tree). Transports:
direct in-process dispatch (loopback) and a loopback-only TCP server
(127.0.0.1) for socket-level tests. No guest, no external network.

Run tests:  python3 tools/test-a2-9p2000.py
"""
from __future__ import annotations

import socket
import struct
import threading
import time
from dataclasses import dataclass, field

__all__ = [
    "NinePError", "ProtocolError", "Qid", "Stat", "Message",
    "encode_message", "decode_message", "pack_str", "pack_qid", "pack_stat",
    "InMemoryServer", "LoopbackClient", "serve_tcp_loopback",
    "MESSAGES", "NOTAG", "NOFID", "QTDIR", "QTFILE",
    "MIN_MSIZE", "MAX_MSG", "MAXWELEM", "MAX_FILE_SIZE",
    "MAX_READ_BYTES",
]

NOTAG = 0xFFFF
NOFID = 0xFFFFFFFF

QTDIR = 0x80
QTFILE = 0x00

# message types
MESSAGES = {
    "Tversion": 100, "Rversion": 101, "Tauth": 102, "Rauth": 103,
    "Tattach": 104, "Rattach": 105, "Terror": 106, "Rerror": 107,
    "Tflush": 108, "Rflush": 109, "Twalk": 110, "Rwalk": 111,
    "Topen": 112, "Ropen": 113, "Tcreate": 114, "Rcreate": 115,
    "Tread": 116, "Rread": 117, "Twrite": 118, "Rwrite": 119,
    "Tclunk": 120, "Rclunk": 121, "Tremove": 122, "Rremove": 123,
    "Tstat": 124, "Rstat": 125, "Twstat": 126, "Rwstat": 127,
}
BY_TYPE = {v: k for k, v in MESSAGES.items()}

# open modes (low 2 bits access; OTRUNC=0x10, ORCLOSE=0x40)
OREAD, OWRITE, ORDWR, OEXEC = 0, 1, 2, 3
OTRUNC, ORCLOSE = 0x10, 0x40
_ALLOWED_OPEN_MODE = 0x03 | OTRUNC | ORCLOSE

DMDIR = 0x80000000
DMAPPEND = 0x40000000
DMEXCL = 0x20000000
DMMOUNT = 0x10000000
DMAUTH = 0x08000000
DMSYMLINK = 0x02000000

MIN_MSIZE = 256
MAX_MSG = 1 << 20
# 9P2000 walk element ceiling (walk(5): nwname/nwqid are at most 16).
MAXWELEM = 16
# In-memory server refuses a single Twrite that would grow a file past
# this size, so one msize-bounded frame cannot force a multi-GiB
# zero-fill allocation from a large offset.
MAX_FILE_SIZE = 1 << 28
# Bounded aggregate loopback reads in LoopbackClient.read_all().
MAX_READ_BYTES = 1 << 20


class NinePError(Exception):
    """An Rerror from the peer (or raised locally as one)."""


class ProtocolError(ValueError):
    """Malformed wire bytes."""


def _check_uint(value, bits, label):
    """Validate an unsigned field instead of silently masking it.

    Masking (fid=-1 -> 0xFFFFFFFF, mode=256 -> 0) corrupts the wire
    value, and struct.pack would otherwise leak a struct.error that is
    not a ProtocolError.  Fail closed with ProtocolError instead.
    """
    if isinstance(value, bool) or not isinstance(value, int) \
            or not 0 <= value <= (1 << bits) - 1:
        raise ProtocolError(
            f"{label} must be an unsigned {bits}-bit integer, got {value!r}")
    return value


@dataclass
class Qid:
    vers: int = 0
    path: int = 0
    qtype: int = 0

    def pack(self) -> bytes:
        # 9P2000 qid: type[1] vers[4] path[8] (stat(5), fcall.h QIDSZ).
        return struct.pack("<BIQ", _check_uint(self.qtype, 8, "qid type"),
                           _check_uint(self.vers, 32, "qid vers"),
                           _check_uint(self.path, 64, "qid path"))

    @staticmethod
    def unpack(buf: bytes, off: int) -> tuple["Qid", int]:
        if not isinstance(buf, (bytes, bytearray, memoryview)):
            raise ProtocolError("qid buffer must be bytes-like")
        if (isinstance(off, bool) or not isinstance(off, int) or off < 0
                or off + 13 > len(buf)):
            raise ProtocolError("truncated qid")
        qtype, vers, path = struct.unpack_from("<BIQ", bytes(buf), off)
        return Qid(vers, path, qtype), off + 13

    @property
    def is_dir(self) -> bool:
        return bool(self.qtype & QTDIR)


def _check_qid(value, label="qid"):
    if not isinstance(value, Qid):
        raise ProtocolError(f"{label} must be a Qid, got {type(value).__name__}")
    return value


def _check_bytes(value, label):
    if not isinstance(value, (bytes, bytearray, memoryview)):
        raise ProtocolError(
            f"{label} must be bytes-like, got {type(value).__name__}")
    return bytes(value)


def pack_str(s: str | bytes) -> bytes:
    if isinstance(s, str):
        b = s.encode("utf-8", "surrogateescape")
    elif isinstance(s, (bytes, bytearray, memoryview)):
        b = bytes(s)
    else:
        raise ProtocolError(
            f"string must be str or bytes-like, got {type(s).__name__}")
    if len(b) > 0xFFFF:
        raise ProtocolError("string too long")
    return struct.pack("<H", len(b)) + b


def _get_str(buf: bytes, off: int) -> tuple[str, int]:
    if off + 2 > len(buf):
        raise ProtocolError("truncated string length")
    (n,) = struct.unpack_from("<H", buf, off)
    off += 2
    if off + n > len(buf):
        raise ProtocolError("truncated string")
    return buf[off:off + n].decode("utf-8", "surrogateescape"), off + n


@dataclass
class Stat:
    type_: int = 0
    dev: int = 0
    qid: Qid = field(default_factory=Qid)
    mode: int = 0
    atime: int = 0
    mtime: int = 0
    length: int = 0
    name: str = ""
    uid: str = ""
    gid: str = ""
    muid: str = ""

    def pack(self) -> bytes:
        body = struct.pack("<HI", _check_uint(self.type_, 16, "stat type"),
                           _check_uint(self.dev, 32, "stat dev"))
        body += _check_qid(self.qid, "stat qid").pack()
        body += struct.pack("<IIIQ", _check_uint(self.mode, 32, "stat mode"),
                            _check_uint(self.atime, 32, "stat atime"),
                            _check_uint(self.mtime, 32, "stat mtime"),
                            _check_uint(self.length, 64, "stat length"))
        body += pack_str(self.name) + pack_str(self.uid) + pack_str(self.gid) + pack_str(self.muid)
        if len(body) > 0xFFFF:
            raise ProtocolError("stat too long")
        return struct.pack("<H", len(body)) + body  # size excludes itself

    @staticmethod
    def unpack(buf: bytes, off: int) -> tuple["Stat", int]:
        if not isinstance(buf, (bytes, bytearray, memoryview)):
            raise ProtocolError("stat buffer must be bytes-like")
        if (isinstance(off, bool) or not isinstance(off, int) or off < 0
                or off + 2 > len(buf)):
            raise ProtocolError("truncated stat size")
        raw = bytes(buf)
        (sz,) = struct.unpack_from("<H", raw, off)
        end = off + 2 + sz
        if end > len(raw):
            raise ProtocolError("truncated stat")
        body = raw[off + 2:end]
        if len(body) < 6:
            raise ProtocolError("truncated stat")
        type_, dev = struct.unpack_from("<HI", body, 0)
        p = 6
        qid, p = Qid.unpack(body, p)
        if p + 20 > len(body):
            raise ProtocolError("truncated stat")
        mode, atime, mtime, length = struct.unpack_from("<IIIQ", body, p)
        p += 20
        name, p = _get_str(body, p)
        uid, p = _get_str(body, p)
        gid, p = _get_str(body, p)
        muid, p = _get_str(body, p)
        if p != len(body):
            raise ProtocolError(
                f"stat size mismatch: consumed {p + 2} of {end - off}")
        return Stat(type_, dev, qid, mode, atime, mtime, length, name, uid, gid, muid), end


def pack_qid(q: Qid) -> bytes:
    return _check_qid(q).pack()


def pack_stat(stat: Stat) -> bytes:
    if not isinstance(stat, Stat):
        raise ProtocolError(
            f"stat must be a Stat, got {type(stat).__name__}")
    return stat.pack()


@dataclass
class Message:
    """A decoded 9P2000 message. `fields` holds type-specific values."""
    type_name: str
    tag: int
    fields: dict = field(default_factory=dict)
    raw: bytes = b""

    @property
    def type_id(self) -> int:
        return MESSAGES[self.type_name]


# Per-type encode fields (mirrors decode). Unknown kwargs fail closed
# instead of being silently dropped, so a typo'd field name can never
# produce a wire frame the caller did not intend (A2-2614).
_ENCODE_FIELDS = {
    "Tversion": {"msize", "version"}, "Rversion": {"msize", "version"},
    "Tauth": {"afid", "uname", "aname"},
    "Rauth": {"aqid"},
    "Tattach": {"fid", "afid", "uname", "aname"},
    "Rattach": {"qid"},
    "Rerror": {"ename"}, "Terror": {"ename"},
    "Tflush": {"oldtag"},
    "Rflush": set(),
    "Twalk": {"fid", "newfid", "wnames"},
    "Rwalk": {"wqlids"},
    "Topen": {"fid", "mode"},
    "Ropen": {"qid", "iounit"}, "Rcreate": {"qid", "iounit"},
    "Tcreate": {"fid", "name", "perm", "mode"},
    "Tread": {"fid", "offset", "count"},
    "Rread": {"data"},
    "Twrite": {"fid", "offset", "data"},
    "Rwrite": {"count"},
    "Tclunk": {"fid"}, "Tremove": {"fid"}, "Tstat": {"fid"},
    "Rclunk": set(), "Rremove": set(), "Rwstat": set(),
    "Rstat": {"stat"},
    "Twstat": {"fid", "stat"},
}


def encode_message(type_name: str, tag: int, **kw) -> bytes:
    """Encode a message. Keyword args are per-type (see decode)."""
    if not isinstance(type_name, str) or type_name not in MESSAGES:
        raise ProtocolError(f"unknown message type {type_name}")
    _check_uint(tag, 16, "tag")
    unknown = set(kw) - _ENCODE_FIELDS[type_name]
    if unknown:
        raise ProtocolError(
            f"{type_name} unknown field(s): {sorted(unknown)}")
    tid = MESSAGES[type_name]

    def req(name):
        if name not in kw:
            raise ProtocolError(f"{type_name} missing field {name}")
        return kw[name]

    p = b""
    u32 = lambda v: struct.pack("<I", _check_uint(v, 32, "u32 field"))
    u64 = lambda v: struct.pack("<Q", _check_uint(v, 64, "u64 field"))
    if type_name in ("Tversion", "Rversion"):
        p = u32(req("msize")) + pack_str(req("version"))
    elif type_name == "Tauth":
        p = u32(req("afid")) + pack_str(req("uname")) + pack_str(req("aname"))
    elif type_name == "Rauth":
        p = _check_qid(req("aqid"), "aqid").pack()
    elif type_name == "Tattach":
        p = (u32(req("fid")) + u32(kw.get("afid", NOFID))
             + pack_str(req("uname")) + pack_str(req("aname")))
    elif type_name == "Rattach":
        p = _check_qid(req("qid")).pack()
    elif type_name in ("Rerror", "Terror"):
        p = pack_str(req("ename"))
    elif type_name == "Tflush":
        p = struct.pack("<H", _check_uint(req("oldtag"), 16, "oldtag"))
    elif type_name == "Rflush":
        p = b""
    elif type_name == "Twalk":
        names = kw.get("wnames", [])
        if not isinstance(names, (list, tuple)):
            raise ProtocolError(
                f"Twalk wnames must be a list or tuple, got {type(names).__name__}")
        if len(names) > MAXWELEM:
            raise ProtocolError(f"Twalk nwname {len(names)} exceeds {MAXWELEM}")
        p = u32(req("fid")) + u32(req("newfid")) + struct.pack("<H", len(names))
        for n in names:
            p += pack_str(n)
    elif type_name == "Rwalk":
        qids = kw.get("wqlids", [])
        if not isinstance(qids, (list, tuple)):
            raise ProtocolError(
                f"Rwalk wqlids must be a list or tuple, got {type(qids).__name__}")
        if len(qids) > MAXWELEM:
            raise ProtocolError(f"Rwalk nwqid {len(qids)} exceeds {MAXWELEM}")
        p = struct.pack("<H", len(qids)) + b"".join(
            _check_qid(q, "Rwalk qid").pack() for q in qids)
    elif type_name == "Topen":
        p = u32(req("fid")) + bytes([_check_uint(req("mode"), 8, "open mode")])
    elif type_name in ("Ropen", "Rcreate"):
        p = _check_qid(req("qid")).pack() + u32(req("iounit"))
    elif type_name == "Tcreate":
        p = (u32(req("fid")) + pack_str(req("name")) + u32(req("perm"))
             + bytes([_check_uint(req("mode"), 8, "create mode")]))
    elif type_name == "Tread":
        p = u32(req("fid")) + u64(req("offset")) + u32(req("count"))
    elif type_name == "Rread":
        data = _check_bytes(req("data"), "Rread data")
        if len(data) > MAX_MSG - 11:
            raise ProtocolError(
                f"message size {11 + len(data)} exceeds MAX_MSG {MAX_MSG}")
        p = u32(len(data)) + data
    elif type_name == "Twrite":
        data = _check_bytes(req("data"), "Twrite data")
        if len(data) > MAX_MSG - 23:
            raise ProtocolError(
                f"message size {23 + len(data)} exceeds MAX_MSG {MAX_MSG}")
        p = u32(req("fid")) + u64(req("offset")) + u32(len(data)) + data
    elif type_name == "Rwrite":
        p = u32(req("count"))
    elif type_name in ("Tclunk", "Tremove", "Tstat"):
        p = u32(req("fid"))
    elif type_name in ("Rclunk", "Rremove", "Rwstat"):
        p = b""
    elif type_name == "Rstat":
        p = pack_stat(req("stat"))
    elif type_name == "Twstat":
        p = u32(req("fid")) + pack_stat(req("stat"))
    else:
        raise ProtocolError(f"unknown message type {type_name}")
    total = 4 + 1 + 2 + len(p)
    if total > MAX_MSG:
        raise ProtocolError(f"message size {total} exceeds MAX_MSG {MAX_MSG}")
    return struct.pack("<IBH", total, tid, tag) + p


def _need(buf: bytes, off: int, n: int) -> None:
    if off + n > len(buf):
        raise ProtocolError("truncated message")


def decode_message(raw: bytes) -> Message:
    if not isinstance(raw, (bytes, bytearray, memoryview)):
        raise ProtocolError(
            f"message must be bytes-like, got {type(raw).__name__}")
    raw = bytes(raw)
    if len(raw) < 7:
        raise ProtocolError("message shorter than size+type+tag")
    size, tid, tag = struct.unpack_from("<IBH", raw, 0)
    if size != len(raw):
        raise ProtocolError(f"size field {size} != actual {len(raw)}")
    if size < 7 or size > MAX_MSG:
        raise ProtocolError(f"bad size {size}")
    name = BY_TYPE.get(tid)
    if name is None:
        raise ProtocolError(f"unknown type id {tid}")
    buf, off, f = raw, 7, {}
    def get_u32():
        nonlocal off
        _need(buf, off, 4); v = struct.unpack_from("<I", buf, off)[0]; off += 4; return v
    def get_u64():
        nonlocal off
        _need(buf, off, 8); v = struct.unpack_from("<Q", buf, off)[0]; off += 8; return v
    def get_u16():
        nonlocal off
        _need(buf, off, 2); v = struct.unpack_from("<H", buf, off)[0]; off += 2; return v
    def get_str():
        nonlocal off
        s, off = _get_str(buf, off); return s
    def get_qid():
        nonlocal off
        q, off = Qid.unpack(buf, off); return q
    def get_byte():
        nonlocal off
        _need(buf, off, 1); v = buf[off]; off += 1; return v
    if name in ("Tversion", "Rversion"):
        f["msize"] = get_u32(); f["version"] = get_str()
    elif name == "Tauth":
        f["afid"] = get_u32(); f["uname"] = get_str(); f["aname"] = get_str()
    elif name == "Rauth":
        f["aqid"] = get_qid()
    elif name == "Tattach":
        f["fid"] = get_u32(); f["afid"] = get_u32(); f["uname"] = get_str(); f["aname"] = get_str()
    elif name == "Rattach":
        f["qid"] = get_qid()
    elif name in ("Rerror", "Terror"):
        f["ename"] = get_str()
    elif name == "Tflush":
        f["oldtag"] = get_u16()
    elif name == "Rflush":
        pass
    elif name == "Twalk":
        f["fid"] = get_u32(); f["newfid"] = get_u32()
        n = get_u16()
        if n > MAXWELEM:
            raise ProtocolError(f"Twalk nwname {n} exceeds {MAXWELEM}")
        f["wnames"] = [get_str() for _ in range(n)]
    elif name == "Rwalk":
        n = get_u16()
        if n > MAXWELEM:
            raise ProtocolError(f"Rwalk nwqid {n} exceeds {MAXWELEM}")
        f["wqlids"] = [get_qid() for _ in range(n)]
    elif name == "Topen":
        f["fid"] = get_u32(); f["mode"] = get_byte()
    elif name in ("Ropen", "Rcreate"):
        f["qid"] = get_qid(); f["iounit"] = get_u32()
    elif name == "Tcreate":
        f["fid"] = get_u32(); f["name"] = get_str(); f["perm"] = get_u32(); f["mode"] = get_byte()
    elif name == "Tread":
        f["fid"] = get_u32(); f["offset"] = get_u64(); f["count"] = get_u32()
    elif name == "Rread":
        cnt = get_u32(); _need(buf, off, cnt); f["data"] = bytes(buf[off:off+cnt]); off += cnt
        if cnt != len(f["data"]):
            raise ProtocolError("Rread count mismatch")
    elif name == "Twrite":
        f["fid"] = get_u32(); f["offset"] = get_u64(); cnt = get_u32()
        _need(buf, off, cnt); f["data"] = bytes(buf[off:off+cnt]); off += cnt
    elif name == "Rwrite":
        f["count"] = get_u32()
    elif name in ("Tclunk", "Tremove", "Tstat"):
        f["fid"] = get_u32()
    elif name in ("Rclunk", "Rremove", "Rwstat"):
        pass
    elif name == "Rstat":
        f["stat"], off = Stat.unpack(buf, off)
    elif name == "Twstat":
        f["fid"] = get_u32(); f["stat"], off = Stat.unpack(buf, off)
    if off != len(buf):
        raise ProtocolError(f"trailing bytes: consumed {off} of {len(buf)}")
    return Message(name, tag, f, raw)


# ---------------------------------------------------------------------------
# In-memory file server
# ---------------------------------------------------------------------------

@dataclass
class _Node:
    name: str
    is_dir: bool
    data: bytearray = field(default_factory=bytearray)
    children: dict = field(default_factory=dict)
    parent: object = None
    qpath: int = 0
    vers: int = 0
    mode: int = 0
    atime: int = 0
    mtime: int = 0

    @property
    def qid(self) -> Qid:
        return Qid(self.vers, self.qpath, QTDIR if self.is_dir else 0)

    def stat(self, type_=0, dev=0) -> Stat:
        return Stat(type_, dev, self.qid, self.mode, self.atime, self.mtime,
                    0 if self.is_dir else len(self.data), self.name,
                    "none", "none", "none")


@dataclass
class _Fid:
    node: _Node
    mode: int | None = None  # None = not open


class InMemoryServer:
    """Minimal 9P2000 server over an in-memory tree. Dispatch is pure."""

    def __init__(self, msize: int = 65536):
        if (isinstance(msize, bool) or not isinstance(msize, int)
                or not MIN_MSIZE <= msize <= MAX_MSG):
            raise ValueError(f"msize must be between {MIN_MSIZE} and {MAX_MSG}")
        self.msize = msize
        self._next_qpath = 1
        now = int(time.time())
        self.root = self._node("", True, mode=DMDIR | 0o755, now=now)
        self.root.parent = self.root
        self.fids: dict[int, _Fid] = {}
        self._lock = threading.Lock()

    def _node(self, name, is_dir, mode=0o644, now=None):
        n = _Node(name, is_dir, mode=(DMDIR | mode) if is_dir else mode,
                  qpath=self._next_qpath, atime=now or int(time.time()),
                  mtime=now or int(time.time()))
        self._next_qpath += 1
        return n

    # -- helpers used by tests / embedding code ---------------------------
    @staticmethod
    def _confined_parts(path: str) -> list:
        """Split a host-helper path into components confined to the root.

        Empty components (leading/trailing/repeated '/') are dropped.
        '.'/'..' components and NUL bytes are rejected so a helper path
        can never name a node outside (or as) the server root via
        parent-pointer tricks: every returned component is a literal
        child name under the previous node.
        """
        if not isinstance(path, str):
            raise ValueError(f"path must be str, got {type(path).__name__}")
        if "\x00" in path:
            raise ValueError("path contains NUL byte")
        parts = [p for p in path.split("/") if p]
        for part in parts:
            if part in (".", ".."):
                raise ValueError(
                    f"path component {part!r} escapes server root: {path!r}")
        return parts

    @staticmethod
    def _check_helper_data(data) -> bytes:
        if not isinstance(data, (bytes, bytearray, memoryview)):
            raise ValueError(
                f"file data must be bytes-like, got {type(data).__name__}")
        size = data.nbytes if isinstance(data, memoryview) else len(data)
        if size > MAX_FILE_SIZE:
            raise ValueError(
                f"file data exceeds MAX_FILE_SIZE {MAX_FILE_SIZE}")
        return bytes(data)

    def add_dir(self, path: str) -> _Node:
        """Create a directory path like 'a/b' (parents must exist)."""
        node = self.root
        for part in self._confined_parts(path):
            child = node.children.get(part)
            if child is None:
                child = self._node(part, True, 0o755)
                child.parent = node
                node.children[part] = child
            elif not child.is_dir:
                raise ValueError(
                    f"path component {part!r} is not a directory")
            node = child
        return node

    def add_file(self, path: str, data: bytes) -> _Node:
        parts = self._confined_parts(path)
        if not parts:
            raise ValueError("file path must name a file under the root")
        data = self._check_helper_data(data)
        parent = self.add_dir("/".join(parts[:-1])) if len(parts) > 1 \
            else self.root
        name = parts[-1]
        if name in parent.children:
            raise ValueError(f"path already exists: {path!r}")
        node = self._node(name, False)
        node.data = bytearray(data)
        node.parent = parent
        parent.children[name] = node
        return node

    def read_file(self, path: str) -> bytes:
        parts = self._confined_parts(path)
        if not parts:
            raise ValueError("file path must name a file under the root")
        node = self.root
        for part in parts:
            if not node.is_dir:
                raise ValueError(
                    f"path component {part!r} is not a directory")
            child = node.children.get(part)
            if child is None:
                raise ValueError(f"file not found: {path!r}")
            node = child
        if node.is_dir:
            raise ValueError(f"path is a directory: {path!r}")
        return bytes(node.data)

    # -- dispatch ----------------------------------------------------------
    def handle(self, raw: bytes) -> bytes | None:
        """Process one message; return reply bytes or None on bad input
        that cannot be tagged (short/bad-size frames)."""
        try:
            msg = decode_message(raw)
        except ProtocolError:
            return None
        if len(raw) > self.msize:
            return encode_message(
                "Rerror", msg.tag,
                ename=f"message size {len(raw)} exceeds msize {self.msize}")
        with self._lock:
            try:
                reply = self._dispatch(msg)
            except NinePError as e:
                reply = encode_message("Rerror", msg.tag, ename=str(e))
            except ProtocolError as e:
                # A dispatch-time codec failure (e.g. an out-of-range
                # stat field on Twstat) must not crash the server.
                reply = encode_message("Rerror", msg.tag, ename=str(e))
            if len(reply) > self.msize:
                return encode_message(
                    "Rerror", msg.tag,
                    ename=f"reply size {len(reply)} exceeds msize {self.msize}")
            return reply

    def _fid(self, fid: int) -> _Fid:
        if fid == NOFID:
            raise NinePError("invalid fid")
        f = self.fids.get(fid)
        if f is None:
            raise NinePError("fid not found")
        return f

    @staticmethod
    def _check_open_mode(mode: int) -> None:
        if mode & ~_ALLOWED_OPEN_MODE:
            raise NinePError("invalid open mode")

    def _dispatch(self, m: Message) -> bytes:
        t, f = m.type_name, m.fields
        if t == "Tversion":
            # Tversion resets the session: existing fids are invalid afterwards.
            self.fids.clear()
            ver = f["version"]
            if ver != "9P2000":
                # No common version: version(5) requires "unknown".
                return encode_message("Rversion", m.tag, msize=self.msize, version="unknown")
            if f["msize"] < MIN_MSIZE:
                raise NinePError(f"msize must be at least {MIN_MSIZE}")
            self.msize = min(self.msize, f["msize"], MAX_MSG)
            return encode_message("Rversion", m.tag, msize=self.msize, version="9P2000")
        if t == "Tattach":
            if f["fid"] == NOFID:
                raise NinePError("invalid fid")
            if f["afid"] != NOFID:
                raise NinePError("authentication not required")
            if f["fid"] in self.fids:
                raise NinePError("fid already in use")
            self.fids[f["fid"]] = _Fid(self.root)
            return encode_message("Rattach", m.tag, qid=self.root.qid)
        if t == "Tauth":
            raise NinePError("authentication not required")
        if t == "Twalk":
            return self._walk(m)
        if t == "Topen":
            return self._open(m)
        if t == "Tcreate":
            return self._create(m)
        if t == "Tread":
            fo = self._fid(f["fid"])
            if fo.mode is None:
                raise NinePError("fid not open")
            off = f["offset"]
            if off > 0xFFFFFFFF:
                raise NinePError("file offset out of range")
            if fo.node.is_dir:
                names = sorted(fo.node.children)
                blob = b"".join(
                    _Dirent(fo.node.children[n]).pack() for n in names)
                # Directory reads are offset-based over the packed blob.
                cnt = min(f["count"], max(0, self.msize - 11))
                data = blob[off:off + cnt] if off < len(blob) else b""
                return encode_message("Rread", m.tag, data=data)
            if (fo.mode & 3) == OWRITE:
                raise NinePError("permission denied")
            cnt = min(f["count"], max(0, self.msize - 11))
            data = bytes(fo.node.data[off:off + cnt])
            return encode_message("Rread", m.tag, data=data)
        if t == "Twrite":
            fo = self._fid(f["fid"])
            if fo.mode is None:
                raise NinePError("fid not open")
            if fo.node.is_dir:
                raise NinePError("is a directory")
            if (fo.mode & 3) == OREAD:
                raise NinePError("permission denied")
            data = f["data"]; off = f["offset"]
            end = off + len(data)
            if off > 0xFFFFFFFF or end > 0xFFFFFFFF:
                raise NinePError("file offset out of range")
            if end > MAX_FILE_SIZE:
                raise NinePError("file too large")
            if not data:
                # A zero-length write is a no-op: in particular, do not
                # zero-fill up to an arbitrary offset just to report 0.
                return encode_message("Rwrite", m.tag, count=0)
            if end > len(fo.node.data):
                fo.node.data.extend(b"\x00" * (end - len(fo.node.data)))
            fo.node.data[off:end] = data
            fo.node.mtime = int(time.time())
            return encode_message("Rwrite", m.tag, count=len(data))
        if t == "Tclunk":
            fo = self._fid(f["fid"])
            # ORCLOSE: remove the file when the fid is clunked.  Never a
            # directory: open(5) makes remove-on-close of a directory illegal.
            if (fo.mode is not None and (fo.mode & ORCLOSE)
                    and fo.node is not self.root and not fo.node.is_dir):
                parent = fo.node.parent
                if parent is not None and parent.children.get(fo.node.name) is fo.node:
                    del parent.children[fo.node.name]
            del self.fids[f["fid"]]
            return encode_message("Rclunk", m.tag)
        if t == "Tremove":
            fo = self._fid(f["fid"])
            try:
                node = fo.node
                if node is self.root:
                    raise NinePError("cannot remove root")
                parent = node.parent
                if parent is None or parent.children.get(node.name) is not node:
                    raise NinePError("file not found")
                if node.is_dir and node.children:
                    raise NinePError("directory not empty")
                del parent.children[node.name]
            finally:
                # remove(5): Tremove clunks fid even when the remove fails.
                self.fids.pop(f["fid"], None)
            return encode_message("Rremove", m.tag)
        if t == "Tstat":
            fo = self._fid(f["fid"])
            return encode_message("Rstat", m.tag, stat=fo.node.stat())
        if t == "Twstat":
            fo = self._fid(f["fid"]); st = f["stat"]
            # Only length (truncate/extend) and mode are honoured; rest ignored.
            if st.length != 0xFFFFFFFFFFFFFFFF and not fo.node.is_dir:
                if st.length > MAX_FILE_SIZE:
                    raise NinePError("file too large")
                cur = fo.node.data
                if st.length < len(cur):
                    del cur[st.length:]
                elif st.length > len(cur):
                    cur.extend(b"\x00" * (st.length - len(cur)))
                fo.node.data = cur
            if st.mode != 0xFFFFFFFF:
                fo.node.mode = ((st.mode & 0o7777)
                                | (DMDIR if fo.node.is_dir else 0))
            fo.node.mtime = int(time.time())
            return encode_message("Rwstat", m.tag)
        if t == "Tflush":
            return encode_message("Rflush", m.tag)
        raise NinePError(f"unimplemented message {t}")

    def _walk(self, m: Message) -> bytes:
        f = m.fields
        src = self._fid(f["fid"])
        if f["newfid"] == NOFID:
            raise NinePError("invalid fid")
        if f["newfid"] != f["fid"] and f["newfid"] in self.fids:
            raise NinePError("fid already in use")
        node = src.node
        qids: list[Qid] = []
        for name in f["wnames"]:
            if not node.is_dir:
                # Non-directory fids cannot resolve child names, '.', or
                # '..'; only an empty walk may clone a file fid.
                break
            if name in ("", "."):
                qids.append(node.qid); continue
            if name == "..":
                # Root's parent is itself, so '..' at the root stays
                # confined to the root instead of escaping it.
                node = node.parent or node
                qids.append(node.qid); continue
            if "/" in name or "\x00" in name:
                break  # a wname is one element; separators never resolve
            child = node.children.get(name)
            if child is None:
                break
            node = child
            qids.append(node.qid)
        if len(qids) == len(f["wnames"]):
            # Success: clone into newfid, or update fid when newfid == fid.
            if f["newfid"] == f["fid"]:
                src.node = node
            else:
                self.fids[f["newfid"]] = _Fid(node)
        # A failed/partial walk leaves both fid and newfid untouched.
        return encode_message("Rwalk", m.tag, wqlids=qids)

    def _open(self, m: Message) -> bytes:
        f = m.fields
        fo = self._fid(f["fid"])
        if fo.mode is not None:
            raise NinePError("fid already open")
        self._check_open_mode(f["mode"])
        access = f["mode"] & 3
        if fo.node.is_dir and access in (OWRITE, ORDWR):
            raise NinePError("permission denied")  # illegal to write a directory (open(5))
        if not fo.node.is_dir and access == OEXEC:
            raise NinePError("permission denied")
        if (f["mode"] & OTRUNC) and access not in (OWRITE, ORDWR):
            raise NinePError("permission denied")  # truncation requires write permission
        if not fo.node.is_dir and (f["mode"] & OTRUNC):
            fo.node.data = bytearray()
        fo.mode = f["mode"]
        return encode_message("Ropen", m.tag, qid=fo.node.qid, iounit=0)

    def _create(self, m: Message) -> bytes:
        f = m.fields
        fo = self._fid(f["fid"])
        if fo.mode is not None:
            raise NinePError("fid already open")
        self._check_open_mode(f["mode"])
        if not fo.node.is_dir:
            raise NinePError("not a directory")
        name = f["name"]
        if "/" in name or "\x00" in name or name in ("", ".", ".."):
            raise NinePError("invalid name")
        if name in fo.node.children:
            raise NinePError("file already exists")
        is_dir = bool(f["perm"] & DMDIR)
        access = f["mode"] & 3
        if is_dir and access in (OWRITE, ORDWR):
            raise NinePError("permission denied")
        if not is_dir and access == OEXEC:
            raise NinePError("permission denied")
        node = self._node(name, is_dir, mode=f["perm"] & 0o7777)
        node.parent = fo.node
        fo.node.children[name] = node
        fo.node = node
        fo.mode = f["mode"]
        return encode_message("Rcreate", m.tag, qid=node.qid, iounit=0)


@dataclass
class _Dirent:
    node: _Node

    def pack(self) -> bytes:
        return self.node.stat().pack()


# ---------------------------------------------------------------------------
# Client (in-process loopback or socket)
# ---------------------------------------------------------------------------

def _expected_reply(type_name: str) -> str:
    """The single non-Rerror reply type a request may legally receive."""
    if type_name.startswith("T"):
        return "R" + type_name[1:]
    return type_name


def _check_read_chunk(chunk):
    if (isinstance(chunk, bool) or not isinstance(chunk, int)
            or not 1 <= chunk <= MAX_MSG):
        raise ProtocolError(f"chunk must be 1..{MAX_MSG}, got {chunk!r}")
    return chunk


def _check_max_read_bytes(max_bytes):
    if (isinstance(max_bytes, bool) or not isinstance(max_bytes, int)
            or not 1 <= max_bytes <= MAX_READ_BYTES):
        raise ProtocolError(
            f"max_bytes must be 1..{MAX_READ_BYTES}, got {max_bytes!r}")
    return max_bytes


class LoopbackClient:
    """Client speaking to an InMemoryServer in-process (or via a
    `send_raw(bytes)->bytes` transport callable)."""

    def __init__(self, server: InMemoryServer | None = None, transport=None,
                 msize: int = 65536):
        if (isinstance(msize, bool) or not isinstance(msize, int)
                or not MIN_MSIZE <= msize <= MAX_MSG):
            raise ValueError(f"msize must be between {MIN_MSIZE} and {MAX_MSG}")
        if transport is None:
            if server is None:
                raise ValueError("need server or transport")
            transport = server.handle
        elif not callable(transport):
            raise ValueError("transport must be callable")
        self._transport = transport
        self.msize = msize
        self._tag = 1
        self.root_fid: int | None = None

    def _call(self, type_name: str, **kw) -> Message:
        tag = self._tag; self._tag = (self._tag + 1) % 0xFFFE + 1
        raw = encode_message(type_name, tag, **kw)
        if len(raw) > self.msize:
            raise ProtocolError(
                f"message size {len(raw)} exceeds msize {self.msize}")
        reply_raw = self._transport(raw)
        if reply_raw is None:
            raise NinePError("no reply (bad frame)")
        if not isinstance(reply_raw, (bytes, bytearray, memoryview)):
            raise ProtocolError(
                f"reply must be bytes-like, got {type(reply_raw).__name__}")
        if len(reply_raw) > self.msize:
            raise ProtocolError(
                f"reply size {len(reply_raw)} exceeds msize {self.msize}")
        m = decode_message(reply_raw)
        if m.tag != tag:
            raise ProtocolError(f"tag mismatch: sent {tag} got {m.tag}")
        if m.type_name == "Rerror":
            raise NinePError(m.fields["ename"])
        expected = _expected_reply(type_name)
        if m.type_name != expected:
            raise ProtocolError(
                f"unexpected reply {m.type_name} for {type_name}, "
                f"expected {expected}")
        return m

    def version(self) -> tuple[int, str]:
        offered = self.msize
        m = self._call("Tversion", msize=offered, version="9P2000")
        ver, got = m.fields["version"], m.fields["msize"]
        if ver != "9P2000":
            raise NinePError(f"version rejected: {ver}")
        if not MIN_MSIZE <= got <= min(offered, MAX_MSG):
            raise ProtocolError(
                f"server returned invalid msize {got} (offered {offered})")
        self.msize = got
        return got, ver

    def attach(self, fid: int, uname="none", aname="") -> Qid:
        m = self._call("Tattach", fid=fid, afid=NOFID, uname=uname, aname=aname)
        self.root_fid = fid
        return m.fields["qid"]

    def walk(self, fid: int, newfid: int, names: list[str]) -> list[Qid]:
        if isinstance(names, (str, bytes, bytearray, memoryview)):
            raise ProtocolError("Twalk wnames must be a sequence of names")
        if isinstance(names, (list, tuple)):
            names = list(names)
            if len(names) > MAXWELEM:
                raise ProtocolError(
                    f"Twalk nwname {len(names)} exceeds {MAXWELEM}")
        else:
            # Bound arbitrary iterables without exhausting an infinite or
            # oversized generator just to reject it.
            converted = []
            try:
                iterator = iter(names)
            except TypeError as exc:
                raise ProtocolError(
                    "Twalk wnames must be a sequence of names") from exc
            for item in iterator:
                if len(converted) >= MAXWELEM:
                    raise ProtocolError(
                        f"Twalk nwname exceeds {MAXWELEM}")
                converted.append(item)
            names = converted
        m = self._call("Twalk", fid=fid, newfid=newfid, wnames=names)
        qids = m.fields["wqlids"]
        if len(qids) > len(names):
            raise ProtocolError(
                f"Rwalk nwqid {len(qids)} exceeds nwname {len(names)}")
        return qids

    def open(self, fid: int, mode: int = OREAD) -> Qid:
        m = self._call("Topen", fid=fid, mode=mode)
        return m.fields["qid"]

    def create(self, fid: int, name: str, perm: int, mode: int = ORDWR) -> Qid:
        m = self._call("Tcreate", fid=fid, name=name, perm=perm, mode=mode)
        return m.fields["qid"]

    def read(self, fid: int, offset: int, count: int) -> bytes:
        m = self._call("Tread", fid=fid, offset=offset, count=count)
        data = m.fields["data"]
        if len(data) > count:
            raise ProtocolError(
                f"Rread data {len(data)} exceeds requested {count}")
        return data

    def read_all(self, fid: int, chunk: int = 8192,
                 max_bytes: int = MAX_READ_BYTES) -> bytes:
        chunk = _check_read_chunk(chunk)
        max_bytes = _check_max_read_bytes(max_bytes)
        out = bytearray(); off = 0
        while True:
            remaining = max_bytes - len(out)
            want = min(chunk, remaining + 1)
            data = self.read(fid, off, want)
            if not data:
                return bytes(out)
            if len(out) + len(data) > max_bytes:
                raise ProtocolError(f"read exceeds max_bytes {max_bytes}")
            out += data; off += len(data)

    def write(self, fid: int, offset: int, data: bytes) -> int:
        data = _check_bytes(data, "Twrite data")
        m = self._call("Twrite", fid=fid, offset=offset, data=data)
        count = m.fields["count"]
        if count > len(data):
            raise ProtocolError(
                f"Rwrite count {count} exceeds {len(data)}")
        return count

    def clunk(self, fid: int) -> None:
        self._call("Tclunk", fid=fid)

    def remove(self, fid: int) -> None:
        self._call("Tremove", fid=fid)

    def stat(self, fid: int) -> Stat:
        m = self._call("Tstat", fid=fid)
        return m.fields["stat"]

    def wstat(self, fid: int, stat: Stat) -> None:
        self._call("Twstat", fid=fid, stat=stat)

    def flush(self, oldtag: int) -> None:
        # NOTAG names no in-flight request, so flushing it is meaningless;
        # the strict facade (a2_9p) enforces the same 0..0xFFFE rule.
        if oldtag == NOTAG:
            raise ProtocolError("Tflush oldtag must not be NOTAG")
        self._call("Tflush", oldtag=oldtag)


def _read_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("eof")
        buf += chunk
    return bytes(buf)


def _validate_loopback_host(host):
    import ipaddress
    if not isinstance(host, str) or not host:
        raise ValueError(f"refusing non-loopback host {host!r}")
    try:
        ip = ipaddress.ip_address(host)
    except ValueError as exc:
        raise ValueError(f"refusing non-loopback host {host!r}") from exc
    if not ip.is_loopback:
        raise ValueError(f"refusing non-loopback host {host!r}")
    if ip.version != 4:
        raise ValueError(f"refusing non-IPv4 loopback host {host!r}")
    return host


def _validate_port(port, allow_zero=False):
    low = 0 if allow_zero else 1
    if (isinstance(port, bool) or not isinstance(port, int)
            or not low <= port <= 65535):
        raise ValueError(f"port must be {low}..65535, got {port!r}")
    return port


def serve_tcp_loopback(server: InMemoryServer, host: str = "127.0.0.1",
                       port: int = 0, ready=None):
    """Serve `server` on a loopback TCP socket until `ready` Event is set
    via shutdown. Returns (thread, bound_port, stop_event). Loopback only:
    refuses non-loopback hosts."""
    _validate_loopback_host(host)
    _validate_port(port, allow_zero=True)
    if ready is not None and not hasattr(ready, "is_set"):
        raise ValueError("ready must be a threading.Event-like object")
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((host, port))
        srv.listen(4)
        srv.settimeout(0.2)
        bound = srv.getsockname()[1]
    except BaseException:
        srv.close()
        raise
    stop = ready if ready is not None else threading.Event()

    def handle_conn(conn):
        # One thread per connection: an idle or slow client must not
        # block later loopback clients until its 5 s recv timeout.
        # Dispatch still serializes on the server lock and all
        # connections share one fid table (see module docs).
        with conn:
            conn.settimeout(5)
            try:
                while not stop.is_set():
                    try:
                        hdr = _read_exact(conn, 4)
                    except (ConnectionError, socket.timeout, OSError):
                        break
                    (size,) = struct.unpack("<I", hdr)
                    if size < 7 or size > MAX_MSG:
                        break
                    raw = hdr + _read_exact(conn, size - 4)
                    reply = server.handle(raw)
                    if reply is not None:
                        conn.sendall(reply)
            except OSError:
                pass

    def run():
        while not stop.is_set():
            try:
                conn, _ = srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=handle_conn, args=(conn,),
                             daemon=True).start()
        srv.close()

    t = threading.Thread(target=run, daemon=True)
    t.start()
    return t, bound, stop


def tcp_transport(host: str, port: int):
    """Return a send_raw transport over a loopback TCP connection."""
    _validate_loopback_host(host)
    _validate_port(port, allow_zero=False)
    sock = socket.create_connection((host, port), timeout=5)

    def send_raw(raw: bytes) -> bytes | None:
        sock.sendall(raw)
        hdr = _read_exact(sock, 4)
        (size,) = struct.unpack("<I", hdr)
        if size < 7 or size > MAX_MSG:
            raise ProtocolError(f"bad reply size {size}")
        return hdr + _read_exact(sock, size - 4)

    send_raw.sock = sock  # caller may close
    return send_raw


def main(argv=None) -> int:
    """Bounded demo CLI over the in-memory server (no sockets/devices).

    Success prints to stdout and exits 0. With --json, failures print
    one JSON object to stderr ({"error", "error_type"}) and exit 1;
    usage errors exit 2. Without --json, failures print a plain
    'error: ...' line to stderr with the same exit codes.
    """
    import json
    import sys
    args = list(sys.argv[1:] if argv is None else argv)
    as_json = "--json" in args
    path = "hello.txt"

    def fail(message, error_type, code):
        if as_json:
            print(json.dumps({"error": message,
                              "error_type": error_type}), file=sys.stderr)
        else:
            print(f"error: {message}", file=sys.stderr)
        return code

    rest = []
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == "--json":
            pass
        elif arg == "--path" and i + 1 < len(args):
            path = args[i + 1]
            i += 1
        elif arg.startswith("--path="):
            path = arg[len("--path="):]
        else:
            rest.append(arg)
        i += 1
    if rest:
        return fail(f"unknown argument(s): {' '.join(rest)}",
                    "usage", 2)
    try:
        srv = InMemoryServer()
        srv.add_file("hello.txt", b"hello 9p2000\n")
        srv.add_file("dir/a.txt", b"AAA")
        c = LoopbackClient(srv)
        version = c.version()
        attach = c.attach(0)
        names = [p for p in path.split("/") if p not in ("", ".")]
        if not names or any(n == ".." for n in names):
            raise NinePError(f"path escapes server root: {path}")
        walk = c.walk(0, 1, names)
        if len(walk) != len(names):
            raise NinePError(f"file not found: {path}")
        c.open(1)
        data = c.read_all(1)
        stat = c.stat(1)
        c.clunk(1); c.clunk(0)
    except (NinePError, ProtocolError, ValueError, OSError) as exc:
        return fail(str(exc) or repr(exc), type(exc).__name__, 1)

    def qid_json(q):
        return {"type": q.qtype, "vers": q.vers, "path": q.path}

    if as_json:
        print(json.dumps({
            "version": {"msize": version[0], "version": version[1]},
            "attach": qid_json(attach),
            "walk": [qid_json(q) for q in walk],
            "path": path,
            "read": data.decode("utf-8", "surrogateescape"),
            "read_hex": data.hex(),
            "stat": {"name": stat.name, "length": stat.length,
                     "mode": stat.mode, "qid": qid_json(stat.qid)},
        }))
    else:
        print("version:", version)
        print("attach:", attach)
        print("walk:", walk)
        print("read:", data)
        print("stat:", stat)
    return 0


if __name__ == "__main__":
    import sys
    sys.exit(main())



