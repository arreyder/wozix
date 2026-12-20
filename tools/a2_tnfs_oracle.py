#!/usr/bin/env python3
"""a2_tnfs_oracle -- host-side FujiNet TNFS protocol oracle over UDP (A2-2186).

Stdlib-only reference client/server + strict wire codec for the modern
FujiNetWIFI/tnfsd TNFS protocol pinned by docs/references/INDEX.md
(toolchains/.src/tnfsd/tnfs-protocol.md, protocol version 1.3, UDP port
16384).  This is the missing modern-protocol companion to:

  * tools/a2_tnfs.py    -- socket-free strict A2-2170 facade (legacy subset,
                           six commands, no READDIR/options, no sockets);
  * tools/a2tnfs.py     -- legacy socket/UDP client (A2-2068/2112/2142);
  * internal/tnfs       -- Go minimal modern client used by tnfsd tests.

Implemented commands (request header conn_id u16le, seq u8, cmd u8;
response header adds status u8 at byte 4):

  MOUNT    0x00  version u16le, mountpoint\\0, user\\0, pass\\0 -> version, retry_ms
  UMOUNT   0x01  header only
  OPENDIR  0x10  path\\0 -> handle u8
  READDIR  0x11  handle u8 -> name\\0, or status EOF (0x21)
  CLOSEDIR 0x12  handle u8
  OPENDIRX 0x17  diropt u8, dirsort u8, max_results u16le, pattern\\0, path\\0
                 -> handle u8, match_count u16le
  READDIRX 0x18  handle u8, count u8 -> extended entries + EOF flag
  READ     0x21  fd u8, count u16le -> count u16le + data, or EOF (0x21)
  WRITE    0x22  fd u8, count u16le, data -> written u16le
  CLOSE    0x23  fd u8
  STAT     0x24  path\\0 -> 22-byte mode/uid/gid/size/atime/mtime/ctime
  LSEEK    0x25  fd u8, whence u8 (0=SET, 1=CUR, 2=END), offset i32le
                 -> position u32le
  OPEN     0x29  flags u16le, mode u16le, path\\0 -> fd u8
  MKDIR    0x13  path\\0
  RMDIR    0x14  path\\0
  TELLDIR  0x15  handle u8 -> position u32le (oracle cursor index; the
                 real tnfsd returns an opaque libc telldir cookie)
  UNLINK   0x26  path\\0
  CHMOD    0x27  mode u16le (server masks & 0o777), path\\0
  RENAME   0x28  oldpath\\0, newpath\\0
  SIZE     0x30  (no payload) -> total KiB u32le
  FREE     0x31  (no payload) -> free KiB u32le
  SIZEBYTES  0x32  (no payload) -> total bytes u64le
  FREEBYTES  0x33  (no payload) -> free bytes u64le
  (SIZE/FREE mirror tnfsd statvfs replies against the in-memory FS
  capacity; see TnfsInMemoryFs.capacity_bytes.)

Datagrams are bounded by MAX_MESSAGE_BYTES = 532 (tnfsd MAXMSGSZ).  The
in-memory tree has deterministic metadata (fixed clock 1700000000), lowest
free u16 session IDs, lowest free u8 fd (0..15) and dir handles (0..7).
Option coverage: mount protocol version/credentials/mountpoint/retry;
OPEN flags O_RDONLY/O_WRONLY/O_RDWR/O_APPEND/O_CREAT/O_TRUNC/O_EXCL and
POSIX create mode; OPENDIRX TNFS_DIROPT_* / TNFS_DIRSORT_* / wildcard /
max_results; READDIRX page count; EAGAIN backoff retry.  No TCP, no real
filesystem, no external network: UDP binds loopback in the tests only.

CLI:
  python3 tools/a2_tnfs_oracle.py --self-test
  python3 tools/a2_tnfs_oracle.py --validate-vectors FILE
  python3 tools/a2_tnfs_oracle.py --demo
  python3 tools/a2_tnfs_oracle.py --decode-request HEX
  python3 tools/a2_tnfs_oracle.py --decode-response HEX

Exit codes: 0 PASS, 1 vector/self-test failure, 2 usage/codec/validation error.
"""
from __future__ import annotations

import argparse
import json
import socket
import struct
import sys
import threading
import time
from dataclasses import dataclass, field
from typing import Any

SCHEMA_ORACLE = "a2-tnfs-oracle-v1"
SCHEMA_VECTORS = "a2-tnfs-vectors-v1"
DEFAULT_PORT = 16384
DEFAULT_HOST = "127.0.0.1"
MAX_MESSAGE_BYTES = 532       # tnfsd MAXMSGSZ
HEADER_BYTES = 4
RESPONSE_HEADER_BYTES = 5
MAX_PAYLOAD_BYTES = MAX_MESSAGE_BYTES - RESPONSE_HEADER_BYTES
MAX_IO_BYTES = 512            # tnfsd MAX_IOSZ
MAX_PATH_BYTES = 255          # tnfsd MAX_TNFSPATH = 256 including NUL
MAX_HOST_CHARS = 253
MAX_READ_BYTES = 1 << 20
MAX_DIR_ENTRIES = 4096
MAX_DIR_PAGES = 256
MAX_TIMEOUT = 60.0
MAX_SESSIONS = 4096
MAX_FDS = 16                  # tnfsd MAX_FD_PER_CONN
MAX_DIR_HANDLES = 8           # tnfsd MAX_DHND_PER_CONN
DEFAULT_CLOCK = 1700000000
PROTOCOL_VERSION = (1, 3)     # tnfsd PROTOVERSION_MSB/LSB = 1 / 3
SUPPORTED_MAJOR = 1
SUPPORTED_MINOR = 3
DEFAULT_RETRY_MS = 1000       # tnfsd TIMEOUT = 0x03E8 ms

# Command IDs (pinned tnfs-protocol.md / tnfs.h).
CMD_MOUNT = 0x00
CMD_UMOUNT = 0x01
CMD_OPENDIR = 0x10
CMD_READDIR = 0x11
CMD_CLOSEDIR = 0x12
CMD_OPENDIRX = 0x17
CMD_READDIRX = 0x18
CMD_READ = 0x21
CMD_WRITE = 0x22
CMD_CLOSE = 0x23
CMD_STAT = 0x24
CMD_LSEEK = 0x25
CMD_OPEN = 0x29
CMD_MKDIR = 0x13
CMD_RMDIR = 0x14
CMD_TELLDIR = 0x15
CMD_UNLINK = 0x26
CMD_CHMOD = 0x27
CMD_RENAME = 0x28
CMD_SIZE = 0x30
CMD_FREE = 0x31
CMD_SIZEBYTES = 0x32
CMD_FREEBYTES = 0x33
# tnfsd device commands 0x30..0x33 (devcmd table); KiB u32 replies for
# SIZE/FREE, byte-exact u64 replies for SIZEBYTES/FREEBYTES.
DEFAULT_CAPACITY_BYTES = 64 * 1024 * 1024

COMMAND_NAMES = {
    CMD_MOUNT: "MOUNT",
    CMD_UMOUNT: "UMOUNT",
    CMD_OPENDIR: "OPENDIR",
    CMD_READDIR: "READDIR",
    CMD_CLOSEDIR: "CLOSEDIR",
    CMD_OPENDIRX: "OPENDIRX",
    CMD_READDIRX: "READDIRX",
    CMD_READ: "READ",
    CMD_WRITE: "WRITE",
    CMD_CLOSE: "CLOSE",
    CMD_STAT: "STAT",
    CMD_LSEEK: "LSEEK",
    CMD_OPEN: "OPEN",
    CMD_MKDIR: "MKDIR",
    CMD_RMDIR: "RMDIR",
    CMD_TELLDIR: "TELLDIR",
    CMD_UNLINK: "UNLINK",
    CMD_CHMOD: "CHMOD",
    CMD_RENAME: "RENAME",
    CMD_SIZE: "SIZE",
    CMD_FREE: "FREE",
    CMD_SIZEBYTES: "SIZEBYTES",
    CMD_FREEBYTES: "FREEBYTES",
}
SUPPORTED_COMMANDS = frozenset(COMMAND_NAMES)

# Error status bytes (tnfsd errortable.h).
ERR_OK = 0x00
ERR_EPERM = 0x01
ERR_ENOENT = 0x02
ERR_EIO = 0x03
ERR_ENXIO = 0x04
ERR_E2BIG = 0x05
ERR_EBADF = 0x06
ERR_EAGAIN = 0x07
ERR_ENOMEM = 0x08
ERR_EACCES = 0x09
ERR_EBUSY = 0x0A
ERR_EEXIST = 0x0B
ERR_ENOTDIR = 0x0C
ERR_EISDIR = 0x0D
ERR_EINVAL = 0x0E
ERR_ENFILE = 0x0F
ERR_EMFILE = 0x10
ERR_EFBIG = 0x11
ERR_ENOSPC = 0x12
ERR_ESPIPE = 0x13
ERR_EROFS = 0x14
ERR_ENAMETOOLONG = 0x15
ERR_ENOSYS = 0x16
ERR_ENOTEMPTY = 0x17
ERR_ELOOP = 0x18
ERR_ENODATA = 0x19
ERR_ENOSTR = 0x1A
ERR_EPROTO = 0x1B
ERR_EBADFD = 0x1C
ERR_EUSERS = 0x1D
ERR_ENOBUFS = 0x1E
ERR_EALREADY = 0x1F
ERR_ESTALE = 0x20
ERR_EOF = 0x21
ERR_EBADSESSION = 0xFF

STATUS_NAMES = {
    ERR_OK: "OK", ERR_EPERM: "EPERM", ERR_ENOENT: "ENOENT",
    ERR_EIO: "EIO", ERR_ENXIO: "ENXIO", ERR_E2BIG: "E2BIG",
    ERR_EBADF: "EBADF", ERR_EAGAIN: "EAGAIN", ERR_ENOMEM: "ENOMEM",
    ERR_EACCES: "EACCES", ERR_EBUSY: "EBUSY", ERR_EEXIST: "EEXIST",
    ERR_ENOTDIR: "ENOTDIR", ERR_EISDIR: "EISDIR", ERR_EINVAL: "EINVAL",
    ERR_ENFILE: "ENFILE", ERR_EMFILE: "EMFILE", ERR_EFBIG: "EFBIG",
    ERR_ENOSPC: "ENOSPC", ERR_ESPIPE: "ESPIPE", ERR_EROFS: "EROFS",
    ERR_ENAMETOOLONG: "ENAMETOOLONG", ERR_ENOSYS: "ENOSYS",
    ERR_ENOTEMPTY: "ENOTEMPTY", ERR_ELOOP: "ELOOP",
    ERR_ENODATA: "ENODATA", ERR_ENOSTR: "ENOSTR", ERR_EPROTO: "EPROTO",
    ERR_EBADFD: "EBADFD", ERR_EUSERS: "EUSERS", ERR_ENOBUFS: "ENOBUFS",
    ERR_EALREADY: "EALREADY", ERR_ESTALE: "ESTALE", ERR_EOF: "EOF",
    ERR_EBADSESSION: "EBADSESSION",
}

# OPEN flags/modes (pinned protocol doc / tnfs_file.h).
O_RDONLY = 0x0001
O_WRONLY = 0x0002
O_RDWR = 0x0003
O_ACCMODE = 0x0003
O_APPEND = 0x0008
O_CREAT = 0x0100
O_TRUNC = 0x0200
O_EXCL = 0x0400
ALLOWED_OPEN_FLAGS = O_ACCMODE | O_APPEND | O_CREAT | O_TRUNC | O_EXCL
WRITE_ONLY_FLAGS = O_APPEND | O_CREAT | O_TRUNC | O_EXCL

SEEK_SET = 0
SEEK_CUR = 1
SEEK_END = 2

S_IFMT = 0o170000
S_IFDIR = 0o040000
S_IFREG = 0o100000

# Directory options (tnfsd directory.h / tnfs-protocol.md).
TNFS_DIROPT_NO_FOLDERSFIRST = 0x01
TNFS_DIROPT_NO_SKIPHIDDEN = 0x02
TNFS_DIROPT_NO_SKIPSPECIAL = 0x04
TNFS_DIROPT_DIR_PATTERN = 0x08
TNFS_DIROPT_TRAVERSE = 0x10
TNFS_DIROPT_NO_FOLDERS = 0x20
SUPPORTED_DIROPT_MASK = (TNFS_DIROPT_NO_FOLDERSFIRST |
                         TNFS_DIROPT_NO_SKIPHIDDEN |
                         TNFS_DIROPT_NO_SKIPSPECIAL |
                         TNFS_DIROPT_DIR_PATTERN |
                         TNFS_DIROPT_NO_FOLDERS)

TNFS_DIRSORT_NONE = 0x01
TNFS_DIRSORT_CASE = 0x02
TNFS_DIRSORT_DESCENDING = 0x04
TNFS_DIRSORT_MODIFIED = 0x08
TNFS_DIRSORT_SIZE = 0x10
SUPPORTED_DIRSORT_MASK = (TNFS_DIRSORT_NONE | TNFS_DIRSORT_CASE |
                          TNFS_DIRSORT_DESCENDING |
                          TNFS_DIRSORT_MODIFIED | TNFS_DIRSORT_SIZE)

TNFS_DIRSTATUS_EOF = 0x01
TNFS_DIRENTRY_DIR = 0x01
TNFS_DIRENTRY_HIDDEN = 0x02
TNFS_DIRENTRY_SPECIAL = 0x04


class TnfsOracleError(ValueError):
    """Base validation/codec error."""


class TnfsCodecError(TnfsOracleError):
    """Malformed TNFS packet or payload."""


class TnfsStatusError(Exception):
    """Protocol error status returned by the server."""

    def __init__(self, status, cmd, payload=b""):
        self.status = int(status)
        self.cmd = cmd
        self.payload = bytes(payload)
        self.name = STATUS_NAMES.get(self.status, "UNKNOWN")
        super().__init__("tnfs %s status 0x%02x (%s)" % (
            COMMAND_NAMES.get(cmd, "cmd-%#x" % (cmd if cmd is not None else 0)),
            self.status, self.name))


class TnfsTransportError(OSError):
    """UDP timeout/transport failure."""


def status_name(code):
    return STATUS_NAMES.get(code, "UNKNOWN")


def _plain_int(value, low, high, name):
    if isinstance(value, bool) or not isinstance(value, int) \
            or not low <= value <= high:
        raise TnfsCodecError("%s out of range: %r" % (name, value))
    return value


def validate_host(host):
    if not isinstance(host, str) or not host:
        raise TnfsCodecError("host must be a non-empty string")
    if len(host) > MAX_HOST_CHARS:
        raise TnfsCodecError("host too long (%d > %d)" % (
            len(host), MAX_HOST_CHARS))
    if any(ord(ch) < 0x21 or ord(ch) == 0x7F for ch in host):
        raise TnfsCodecError("host contains whitespace or control characters")
    return host


def _bytes(value, name):
    if not isinstance(value, (bytes, bytearray, memoryview)):
        raise TnfsCodecError("%s must be bytes-like" % name)
    return bytes(value)


def _version_u16(version):
    if not (isinstance(version, (tuple, list)) and len(version) == 2):
        raise TnfsCodecError("version must be (major, minor)")
    major = _plain_int(version[0], 0, 255, "version major")
    minor = _plain_int(version[1], 0, 255, "version minor")
    return (major << 8) | minor


def _version_tuple(value):
    return ((value >> 8) & 0xFF, value & 0xFF)


def encode_cstr(value, name="string"):
    if not isinstance(value, str):
        raise TnfsCodecError("%s must be str" % name)
    raw = value.encode("utf-8")
    if b"\x00" in raw:
        raise TnfsCodecError("NUL in %s" % name)
    if len(raw) + 1 > MAX_PATH_BYTES + 1:
        raise TnfsCodecError("%s too long (%d bytes)" % (name, len(raw)))
    return raw + b"\x00"


class _Reader:
    def __init__(self, payload):
        self.data = _bytes(payload, "payload")
        self.off = 0

    def remaining(self):
        return len(self.data) - self.off

    def take(self, n, what="field"):
        n = _plain_int(n, 0, len(self.data), "length")
        if self.off + n > len(self.data):
            raise TnfsCodecError("truncated %s" % what)
        out = self.data[self.off:self.off + n]
        self.off += n
        return out

    def u8(self, what="u8"):
        return self.take(1, what)[0]

    def u16(self, what="u16le"):
        return struct.unpack("<H", self.take(2, what))[0]

    def u32(self, what="u32le"):
        return struct.unpack("<I", self.take(4, what))[0]

    def cstr(self, what="string"):
        end = self.data.find(b"\x00", self.off)
        if end < 0:
            raise TnfsCodecError("unterminated %s" % what)
        raw = self.data[self.off:end]
        self.off = end + 1
        try:
            return raw.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise TnfsCodecError("%s is not valid UTF-8" % what) from exc

    def rest(self):
        out = self.data[self.off:]
        self.off = len(self.data)
        return out

    def end(self, what="payload"):
        if self.off != len(self.data):
            raise TnfsCodecError("trailing bytes in %s (%d left)" % (
                what, len(self.data) - self.off))


@dataclass(frozen=True)
class TnfsRequest:
    conn_id: int
    seq: int
    cmd: int
    payload: bytes = b""


@dataclass(frozen=True)
class TnfsResponse:
    conn_id: int
    seq: int
    cmd: int
    status: int
    payload: bytes = b""


@dataclass(frozen=True)
class MountPayload:
    version: tuple[int, int]
    mountpoint: str
    user: str
    password: str


@dataclass(frozen=True)
class OpenPayload:
    flags: int
    mode: int
    path: str


@dataclass(frozen=True)
class ReadPayload:
    fd: int
    count: int


@dataclass(frozen=True)
class WritePayload:
    fd: int
    data: bytes


@dataclass(frozen=True)
class LseekPayload:
    fd: int
    offset: int
    whence: int


@dataclass(frozen=True)
class ReadDirXPayload:
    handle: int
    count: int


@dataclass(frozen=True)
class ChmodPayload:
    mode: int
    path: str


@dataclass(frozen=True)
class RenamePayload:
    old_path: str
    new_path: str


@dataclass(frozen=True)
class OpenDirXPayload:
    diropt: int
    dirsort: int
    max_results: int
    wildcard: str
    path: str


@dataclass(frozen=True)
class TnfsStat:
    mode: int
    uid: int
    gid: int
    size: int
    atime: int
    mtime: int
    ctime: int

    @property
    def is_dir(self):
        return (self.mode & S_IFMT) == S_IFDIR

    @property
    def is_file(self):
        return (self.mode & S_IFMT) == S_IFREG


@dataclass(frozen=True)
class ReaddirxEntry:
    flags: int
    size: int
    mtime: int
    ctime: int
    name: str


@dataclass(frozen=True)
class ReaddirxReply:
    count: int
    dir_status: int
    pos: int
    entries: tuple[ReaddirxEntry, ...]


# ---- envelope codec -------------------------------------------------------

def encode_request(conn_id, seq, cmd, payload=b""):
    conn_id = _plain_int(conn_id, 0, 0xFFFF, "conn_id")
    seq = _plain_int(seq, 0, 0xFF, "seq")
    cmd = _plain_int(cmd, 0, 0xFF, "cmd")
    payload = _bytes(payload, "payload")
    total = HEADER_BYTES + len(payload)
    if total > MAX_MESSAGE_BYTES:
        raise TnfsCodecError("request too large (%d > %d)" % (
            total, MAX_MESSAGE_BYTES))
    return struct.pack("<HBB", conn_id, seq, cmd) + payload


def decode_request(data):
    data = _bytes(data, "request")
    if len(data) < HEADER_BYTES:
        raise TnfsCodecError("truncated request (%d < %d)" % (
            len(data), HEADER_BYTES))
    if len(data) > MAX_MESSAGE_BYTES:
        raise TnfsCodecError("request too large (%d > %d)" % (
            len(data), MAX_MESSAGE_BYTES))
    conn_id, seq, cmd = struct.unpack_from("<HBB", data, 0)
    return TnfsRequest(conn_id, seq, cmd, data[HEADER_BYTES:])


def encode_response(conn_id, seq, cmd, status, payload=b""):
    conn_id = _plain_int(conn_id, 0, 0xFFFF, "conn_id")
    seq = _plain_int(seq, 0, 0xFF, "seq")
    cmd = _plain_int(cmd, 0, 0xFF, "cmd")
    status = _plain_int(status, 0, 0xFF, "status")
    payload = _bytes(payload, "payload")
    total = RESPONSE_HEADER_BYTES + len(payload)
    if total > MAX_MESSAGE_BYTES:
        raise TnfsCodecError("response too large (%d > %d)" % (
            total, MAX_MESSAGE_BYTES))
    return struct.pack("<HBBB", conn_id, seq, cmd, status) + payload


def decode_response(data):
    data = _bytes(data, "response")
    if len(data) < RESPONSE_HEADER_BYTES:
        raise TnfsCodecError("truncated response (%d < %d)" % (
            len(data), RESPONSE_HEADER_BYTES))
    if len(data) > MAX_MESSAGE_BYTES:
        raise TnfsCodecError("response too large (%d > %d)" % (
            len(data), MAX_MESSAGE_BYTES))
    conn_id, seq, cmd, status = struct.unpack_from("<HBBB", data, 0)
    return TnfsResponse(conn_id, seq, cmd, status,
                        data[RESPONSE_HEADER_BYTES:])


# ---- per-command payload codec -------------------------------------------

def encode_mount_payload(mountpoint="/", user="", password="",
                         version=PROTOCOL_VERSION):
    return (struct.pack("<H", _version_u16(version)) +
            encode_cstr(mountpoint, "mountpoint") +
            encode_cstr(user, "user") +
            encode_cstr(password, "password"))


def decode_mount_payload(payload):
    r = _Reader(payload)
    version = _version_tuple(r.u16("mount version"))
    mountpoint = r.cstr("mountpoint")
    user = r.cstr("user")
    password = r.cstr("password")
    r.end("MOUNT payload")
    return MountPayload(version, mountpoint, user, password)


def encode_mount_reply(version=PROTOCOL_VERSION, retry_ms=DEFAULT_RETRY_MS):
    retry_ms = _plain_int(retry_ms, 0, 0xFFFF, "retry_ms")
    return struct.pack("<HH", _version_u16(version), retry_ms)


def decode_mount_reply(payload):
    r = _Reader(payload)
    if r.remaining() != 4:
        raise TnfsCodecError("MOUNT success payload must be 4 bytes")
    version = _version_tuple(r.u16())
    retry_ms = r.u16()
    return version, retry_ms


def decode_mount_error_payload(payload):
    r = _Reader(payload)
    if r.remaining() != 2:
        raise TnfsCodecError("MOUNT error payload must be version u16le")
    return _version_tuple(r.u16())


def encode_open_payload(flags, mode, path):
    flags = _plain_int(flags, 0, 0xFFFF, "flags")
    mode = _plain_int(mode, 0, 0xFFFF, "mode")
    return struct.pack("<HH", flags, mode) + encode_cstr(path, "path")


def decode_open_payload(payload):
    r = _Reader(payload)
    flags = r.u16("open flags")
    mode = r.u16("open mode")
    path = r.cstr("path")
    r.end("OPEN payload")
    return OpenPayload(flags, mode, path)


def encode_fd_payload(fd, what="fd"):
    fd = _plain_int(fd, 0, 0xFF, what)
    return bytes([fd])


def decode_fd_payload(payload, what="fd"):
    r = _Reader(payload)
    fd = r.u8(what)
    r.end(what + " payload")
    return fd


def encode_read_payload(fd, count):
    fd = _plain_int(fd, 0, 0xFF, "fd")
    count = _plain_int(count, 0, 0xFFFF, "count")
    return struct.pack("<BH", fd, count)


def decode_read_payload(payload):
    r = _Reader(payload)
    fd = r.u8("fd")
    count = r.u16("read count")
    r.end("READ payload")
    return ReadPayload(fd, count)


def encode_read_reply(data):
    data = _bytes(data, "read data")
    if len(data) > MAX_IO_BYTES:
        raise TnfsCodecError("READ data too large (%d > %d)" % (
            len(data), MAX_IO_BYTES))
    return struct.pack("<H", len(data)) + data


def decode_read_reply(payload):
    r = _Reader(payload)
    n = r.u16("read length")
    data = r.rest()
    if n != len(data):
        raise TnfsCodecError("READ length mismatch: %d != %d" % (n, len(data)))
    if n > MAX_IO_BYTES:
        raise TnfsCodecError("READ reply too large (%d > %d)" % (
            n, MAX_IO_BYTES))
    return data


def encode_write_payload(fd, data):
    fd = _plain_int(fd, 0, 0xFF, "fd")
    data = _bytes(data, "write data")
    if len(data) > MAX_IO_BYTES:
        raise TnfsCodecError("WRITE data too large (%d > %d)" % (
            len(data), MAX_IO_BYTES))
    return struct.pack("<BH", fd, len(data)) + data


def decode_write_payload(payload):
    r = _Reader(payload)
    fd = r.u8("fd")
    count = r.u16("write count")
    data = r.rest()
    if count != len(data):
        raise TnfsCodecError("WRITE count mismatch: %d != %d" % (
            count, len(data)))
    if count > MAX_IO_BYTES:
        raise TnfsCodecError("WRITE too large (%d > %d)" % (
            count, MAX_IO_BYTES))
    return WritePayload(fd, data)


def encode_lseek_payload(fd, offset, whence=SEEK_SET):
    fd = _plain_int(fd, 0, 0xFF, "fd")
    offset = _plain_int(offset, -0x80000000, 0x7FFFFFFF, "seek offset")
    whence = _plain_int(whence, SEEK_SET, SEEK_END, "seek whence")
    return struct.pack("<BBi", fd, whence, offset)


def decode_lseek_payload(payload):
    r = _Reader(payload)
    if r.remaining() != 6:
        raise TnfsCodecError("LSEEK payload must be exactly 6 bytes")
    fd = r.u8("fd")
    whence = r.u8("seek whence")
    if whence not in (SEEK_SET, SEEK_CUR, SEEK_END):
        raise TnfsCodecError("invalid LSEEK whence %d" % whence)
    offset = struct.unpack("<i", r.take(4, "seek offset"))[0]
    return LseekPayload(fd, offset, whence)


def encode_lseek_reply(position):
    position = _plain_int(position, 0, 0xFFFFFFFF, "seek position")
    return struct.pack("<I", position)


def decode_lseek_reply(payload):
    r = _Reader(payload)
    if r.remaining() != 4:
        raise TnfsCodecError("LSEEK reply must be exactly 4 bytes")
    return r.u32("seek position")


def encode_u16_reply(value):
    return struct.pack("<H", _plain_int(value, 0, 0xFFFF, "u16"))


def decode_u16_reply(payload, what="reply"):
    r = _Reader(payload)
    if r.remaining() != 2:
        raise TnfsCodecError("%s payload must be 2 bytes" % what)
    return r.u16()


def encode_path_payload(path):
    return encode_cstr(path, "path")


def decode_path_payload(payload, what="path"):
    r = _Reader(payload)
    path = r.cstr(what)
    r.end(what + " payload")
    return path


def encode_chmod_payload(mode, path):
    mode = _plain_int(mode, 0, 0xFFFF, "chmod mode")
    return struct.pack("<H", mode) + encode_cstr(path, "path")


def decode_chmod_payload(payload):
    r = _Reader(payload)
    mode = r.u16("chmod mode")
    path = r.cstr("path")
    r.end("CHMOD payload")
    return ChmodPayload(mode, path)


def encode_rename_payload(old_path, new_path):
    return (encode_cstr(old_path, "old path") +
            encode_cstr(new_path, "new path"))


def decode_rename_payload(payload):
    r = _Reader(payload)
    old_path = r.cstr("old path")
    new_path = r.cstr("new path")
    r.end("RENAME payload")
    return RenamePayload(old_path, new_path)


def encode_u64_reply(value):
    return struct.pack("<Q", _plain_int(value, 0, 0xFFFFFFFFFFFFFFFF, "u64"))


def decode_u64_reply(payload, what="reply"):
    r = _Reader(payload)
    if r.remaining() != 8:
        raise TnfsCodecError("%s payload must be 8 bytes" % what)
    return struct.unpack("<Q", r.take(8, what))[0]


def encode_stat_payload(stat):
    if not isinstance(stat, TnfsStat):
        raise TnfsCodecError("stat must be TnfsStat")
    return struct.pack("<HHHIIII", stat.mode, stat.uid, stat.gid,
                        stat.size, stat.atime, stat.mtime, stat.ctime)


def decode_stat_payload(payload):
    r = _Reader(payload)
    if r.remaining() != 22:
        raise TnfsCodecError("STAT payload must be exactly 22 bytes")
    return TnfsStat(r.u16("mode"), r.u16("uid"), r.u16("gid"), r.u32("size"),
                    r.u32("atime"), r.u32("mtime"), r.u32("ctime"))


def encode_opendirx_payload(diropt, dirsort, max_results, wildcard, path):
    diropt = _plain_int(diropt, 0, 0xFF, "diropt")
    dirsort = _plain_int(dirsort, 0, 0xFF, "dirsort")
    max_results = _plain_int(max_results, 0, 0xFFFF, "max_results")
    return (struct.pack("<BBH", diropt, dirsort, max_results) +
            encode_cstr(wildcard, "wildcard") +
            encode_cstr(path, "path"))


def decode_opendirx_payload(payload):
    r = _Reader(payload)
    diropt = r.u8("diropt")
    dirsort = r.u8("dirsort")
    max_results = r.u16("max_results")
    wildcard = r.cstr("wildcard")
    path = r.cstr("path")
    r.end("OPENDIRX payload")
    return OpenDirXPayload(diropt, dirsort, max_results, wildcard, path)


def encode_opendir_reply(handle, count=None):
    handle = _plain_int(handle, 0, 0xFF, "dir handle")
    if count is None:
        return bytes([handle])
    return struct.pack("<BH", handle, _plain_int(count, 0, 0xFFFF, "count"))


def decode_opendir_reply(payload):
    r = _Reader(payload)
    handle = r.u8("dir handle")
    r.end("OPENDIR reply")
    return handle


def decode_opendirx_reply(payload):
    r = _Reader(payload)
    if r.remaining() != 3:
        raise TnfsCodecError("OPENDIRX reply must be 3 bytes")
    handle = r.u8("dir handle")
    count = r.u16("entry count")
    return handle, count


def encode_readdir_reply(name):
    return encode_cstr(name, "entry name")


def decode_readdir_reply(payload):
    r = _Reader(payload)
    name = r.cstr("entry name")
    r.end("READDIR reply")
    return name


def encode_readdirx_payload(handle, count):
    return struct.pack("<BB",
                       _plain_int(handle, 0, 0xFF, "dir handle"),
                       _plain_int(count, 0, 0xFF, "entry count"))


def decode_readdirx_payload(payload):
    r = _Reader(payload)
    if r.remaining() != 2:
        raise TnfsCodecError("READDIRX payload must be 2 bytes")
    return ReadDirXPayload(r.u8("dir handle"), r.u8("entry count"))


def encode_readdirx_reply(reply):
    if not isinstance(reply, ReaddirxReply):
        raise TnfsCodecError("reply must be ReaddirxReply")
    if not 0 <= reply.count <= 0xFF:
        raise TnfsCodecError("READDIRX count out of range")
    if len(reply.entries) != reply.count:
        raise TnfsCodecError("READDIRX count/entries mismatch")
    out = struct.pack("<BBH", reply.count, reply.dir_status, reply.pos)
    for ent in reply.entries:
        out += struct.pack("<BIII", ent.flags, ent.size, ent.mtime,
                           ent.ctime)
        out += encode_cstr(ent.name, "entry name")
    if len(out) > MAX_PAYLOAD_BYTES:
        raise TnfsCodecError("READDIRX payload too large (%d > %d)" % (
            len(out), MAX_PAYLOAD_BYTES))
    return out


def decode_readdirx_reply(payload):
    r = _Reader(payload)
    if r.remaining() < 4:
        raise TnfsCodecError("truncated READDIRX reply header")
    count = r.u8("entry count")
    dir_status = r.u8("dir status")
    pos = r.u16("dir position")
    entries = []
    for _ in range(count):
        if r.remaining() < 13:
            raise TnfsCodecError("truncated READDIRX entry")
        flags = r.u8("entry flags")
        size = r.u32("entry size")
        mtime = r.u32("entry mtime")
        ctime = r.u32("entry ctime")
        name = r.cstr("entry name")
        entries.append(ReaddirxEntry(flags, size, mtime, ctime, name))
    r.end("READDIRX reply")
    return ReaddirxReply(count, dir_status, pos, tuple(entries))


# ---- filesystem fixture ---------------------------------------------------

@dataclass
class _Node:
    is_dir: bool
    data: bytearray = field(default_factory=bytearray)
    mode: int = S_IFREG | 0o644
    uid: int = 0
    gid: int = 0
    atime: int = DEFAULT_CLOCK
    mtime: int = DEFAULT_CLOCK
    ctime: int = DEFAULT_CLOCK

    def stat(self):
        return TnfsStat(self.mode, self.uid, self.gid,
                        len(self.data) if self.is_dir else len(self.data),
                        self.atime, self.mtime, self.ctime)

    def size(self):
        return len(self.data)


class TnfsInMemoryFs:
    """Deterministic TNFS virtual filesystem tree."""

    def __init__(self, clock=DEFAULT_CLOCK,
                 capacity_bytes=DEFAULT_CAPACITY_BYTES):
        self.clock = _plain_int(clock, 0, 0xFFFFFFFF, "clock")
        self.capacity_bytes = _plain_int(
            capacity_bytes, 0, 0xFFFFFFFFFFFFFFFF, "capacity_bytes")
        self.nodes = {
            "/": _Node(True, bytearray(), S_IFDIR | 0o755, 0, 0,
                       self.clock, self.clock, self.clock)
        }

    def _parents(self, path):
        parts = path.strip("/").split("/") if path != "/" else []
        return ["/" + "/".join(parts[:i]) for i in range(1, len(parts))]

    def _ensure_parents(self, path):
        for parent in self._parents(path):
            node = self.nodes.get(parent)
            if node is None:
                self.nodes[parent] = _Node(True, bytearray(), S_IFDIR | 0o755,
                                           0, 0, self.clock, self.clock,
                                           self.clock)
            elif not node.is_dir:
                raise ValueError("parent is a file: %s" % parent)

    def normalize(self, path, what="path"):
        if not isinstance(path, str):
            raise TnfsCodecError("%s must be str" % what)
        if not path.startswith("/"):
            raise ValueError("%s must be absolute: %r" % (what, path))
        if len(path.encode("utf-8")) > MAX_PATH_BYTES:
            raise TnfsCodecError("%s too long" % what)
        parts = []
        for part in path.split("/"):
            if part == "" or part == ".":
                continue
            if part == "..":
                raise ValueError("%s may not contain '..'" % what)
            parts.append(part)
        norm = "/" + "/".join(parts)
        if len(norm.encode("utf-8")) > MAX_PATH_BYTES:
            raise TnfsCodecError("%s too long" % what)
        return norm

    def add_dir(self, path, mode=S_IFDIR | 0o755, mtime=None, ctime=None):
        norm = self.normalize(path)
        self._ensure_parents(norm)
        t = self.clock if mtime is None else mtime
        c = self.clock if ctime is None else ctime
        if norm in self.nodes and not self.nodes[norm].is_dir:
            raise ValueError("existing file at %s" % norm)
        self.nodes[norm] = _Node(True, bytearray(), S_IFDIR | (mode & 0o7777),
                                 0, 0, t, t, c)
        return norm

    def add_file(self, path, data=b"", mode=S_IFREG | 0o644, mtime=None,
                 ctime=None):
        norm = self.normalize(path)
        if norm == "/":
            raise ValueError("cannot replace root")
        if norm in self.nodes and self.nodes[norm].is_dir:
            raise ValueError("existing dir at %s" % norm)
        self._ensure_parents(norm)
        raw = bytes(data)
        t = self.clock if mtime is None else mtime
        c = self.clock if ctime is None else ctime
        self.nodes[norm] = _Node(False, bytearray(raw),
                                 S_IFREG | (mode & 0o7777), 0, 0, t, t, c)
        return norm

    def used_bytes(self):
        return sum(len(n.data) for n in self.nodes.values() if not n.is_dir)

    def free_bytes(self):
        return max(0, self.capacity_bytes - self.used_bytes())

    def read_file(self, path):
        node = self.nodes.get(self.normalize(path))
        if node is None or node.is_dir:
            raise KeyError(path)
        return bytes(node.data)

    def children(self, path):
        norm = self.normalize(path)
        prefix = norm.rstrip("/") + "/"
        out = []
        for name in self.nodes:
            if name == norm or not name.startswith(prefix):
                continue
            tail = name[len(prefix):]
            if "/" not in tail:
                out.append(tail)
        out.sort(key=lambda s: (s.lower(), s))
        return out

    def apply_setup(self, setup):
        if not setup:
            return
        if "capacity_bytes" in setup:
            self.capacity_bytes = _plain_int(
                setup["capacity_bytes"], 0, 0xFFFFFFFFFFFFFFFF,
                "capacity_bytes")
        if "clock" in setup:
            self.clock = _plain_int(setup["clock"], 0, 0xFFFFFFFF, "clock")
            for node in self.nodes.values():
                node.atime = node.mtime = node.ctime = self.clock
        for item in setup.get("dirs", []):
            if isinstance(item, str):
                self.add_dir(item)
            else:
                self.add_dir(item["path"], mode=int(item.get("mode", 0o755),
                              8) if isinstance(item.get("mode"), str)
                               else int(item.get("mode", 0o755)),
                               mtime=item.get("mtime"),
                               ctime=item.get("ctime"))
        for item in setup.get("files", []):
            path = item["path"]
            if "data_hex" in item:
                data = bytes.fromhex(item["data_hex"])
            else:
                data = str(item.get("data", "")).encode("utf-8")
            mode = item.get("mode", 0o644)
            if isinstance(mode, str):
                mode = int(mode, 8)
            self.add_file(path, data, mode=mode, mtime=item.get("mtime"),
                          ctime=item.get("ctime"))


def _wildcard_match(pattern, name):
    """tnfsd directory.c wildcard(): case-insensitive, '?' never matches '.'."""
    def rec(pi, si):
        while True:
            if pi == len(pattern):
                return si == len(name)
            p = pattern[pi]
            if p == "*":
                while pi < len(pattern) and pattern[pi] == "*":
                    pi += 1
                if pi == len(pattern):
                    return True
                for k in range(si, len(name) + 1):
                    if rec(pi, k):
                        return True
                return False
            if si >= len(name):
                return False
            if p == "?":
                if name[si] == ".":
                    return False
            else:
                if name[si].lower() != p.lower():
                    return False
            si += 1
            pi += 1
    return rec(0, 0)


# ---- server/session state -------------------------------------------------

@dataclass
class _OpenFile:
    node_path: str
    flags: int
    mode: int
    pos: int = 0

    @property
    def access(self):
        return self.flags & O_ACCMODE

    @property
    def readable(self):
        return self.access in (O_RDONLY, O_RDWR)

    @property
    def writable(self):
        return self.access in (O_WRONLY, O_RDWR)


@dataclass
class _DirHandle:
    path: str
    extended: bool
    names: list[str]
    entries: list[ReaddirxEntry]
    cursor: int = 0


@dataclass
class _Session:
    sid: int
    peer: Any
    root: str
    fds: dict[int, _OpenFile] = field(default_factory=dict)
    dirs: dict[int, _DirHandle] = field(default_factory=dict)
    request_version: tuple[int, int] = PROTOCOL_VERSION


class TnfsOracleServer:
    """In-memory TNFS 1.3 protocol server with deterministic state."""

    def __init__(self, fs=None, *, protocol_version=PROTOCOL_VERSION,
                 min_retry_ms=DEFAULT_RETRY_MS, credentials=None,
                 clock=DEFAULT_CLOCK, eagain_once_cmd=None,
                 eagain_retry_ms=1):
        self.fs = fs if fs is not None else TnfsInMemoryFs(clock)
        self.protocol_version = protocol_version
        if not (isinstance(protocol_version, (tuple, list)) and
                len(protocol_version) == 2):
            raise TnfsCodecError("protocol_version must be (major, minor)")
        self.protocol_version = (int(protocol_version[0]),
                                 int(protocol_version[1]))
        if not (0 <= self.protocol_version[0] <= 255 and
                0 <= self.protocol_version[1] <= 255):
            raise TnfsCodecError("protocol_version out of range")
        self.min_retry_ms = _plain_int(min_retry_ms, 0, 0xFFFF, "min_retry_ms")
        if credentials is not None and not isinstance(credentials, dict):
            raise TnfsCodecError("credentials must be a dict or None")
        self.credentials = dict(credentials) if credentials is not None else None
        self.eagain_once_cmd = eagain_once_cmd
        self.eagain_retry_ms = _plain_int(eagain_retry_ms, 0, 0xFFFF,
                                          "eagain_retry_ms")
        self.sessions: dict[tuple[Any, int], _Session] = {}
        self._next_sid = 1
        self._eagain_done = False
        self._sock = None
        self._thread = None
        self._stop = None
        self._lock = threading.Lock()
        self.port = None

    # ---- session helpers ----
    def _new_sid(self):
        for _ in range(0xFFFF):
            sid = self._next_sid
            self._next_sid = 1 if self._next_sid >= 0xFFFF else self._next_sid + 1
            if all(existing != sid for (_, existing) in self.sessions):
                return sid
        raise TnfsStatusError(ERR_ENFILE, CMD_MOUNT)

    def _session(self, peer, conn_id):
        return self.sessions.get((peer, conn_id))

    def _resolve(self, session, raw_path):
        try:
            if not raw_path.startswith("/"):
                return None, ERR_EINVAL
            if ".." in raw_path:
                return None, ERR_EINVAL
            norm = self.fs.normalize(raw_path)
        except TnfsCodecError:
            return None, ERR_ENAMETOOLONG
        except ValueError:
            return None, ERR_EINVAL
        if session.root == "/":
            return norm, ERR_OK
        if norm == "/":
            return session.root, ERR_OK
        joined = session.root.rstrip("/") + norm
        try:
            norm2 = self.fs.normalize(joined)
        except TnfsCodecError:
            return None, ERR_ENAMETOOLONG
        except ValueError:
            return None, ERR_EINVAL
        return norm2, ERR_OK

    @staticmethod
    def _response(req, status, payload=b"", conn_id=None):
        cid = req.conn_id if conn_id is None else conn_id
        return encode_response(cid, req.seq, req.cmd, status, payload)

    def _mount(self, req, peer):
        try:
            m = decode_mount_payload(req.payload)
        except TnfsCodecError:
            # tnfsd rejects an unterminated MOUNT without a reply; this
            # oracle exposes the strict codec error to direct callers.
            raise
        ver_bytes = struct.pack("<H", _version_u16(self.protocol_version))
        major, minor = m.version
        if major != self.protocol_version[0] or minor > self.protocol_version[1]:
            return self._response(req, ERR_EPROTO, ver_bytes, conn_id=0)
        if self.credentials is not None:
            if self.credentials.get(m.user) != m.password:
                return self._response(req, ERR_EACCES, ver_bytes, conn_id=0)
        try:
            root = self.fs.normalize(m.mountpoint)
        except TnfsCodecError:
            return self._response(req, ERR_ENAMETOOLONG, ver_bytes, conn_id=0)
        except ValueError:
            return self._response(req, ERR_EINVAL, ver_bytes, conn_id=0)
        node = self.fs.nodes.get(root)
        if node is None:
            return self._response(req, ERR_ENOENT, ver_bytes, conn_id=0)
        if not node.is_dir:
            return self._response(req, ERR_ENOTDIR, ver_bytes, conn_id=0)
        with self._lock:
            if len(self.sessions) >= MAX_SESSIONS:
                return self._response(req, ERR_ENFILE, ver_bytes, conn_id=0)
            sid = self._new_sid()
            self.sessions[(peer, sid)] = _Session(sid, peer, root,
                                                  request_version=m.version)
        return self._response(
            req, ERR_OK,
            encode_mount_reply(self.protocol_version, self.min_retry_ms),
            conn_id=sid)

    def _maybe_eagain(self, req):
        if self.eagain_once_cmd == req.cmd and not self._eagain_done:
            self._eagain_done = True
            return self._response(req, ERR_EAGAIN,
                                  encode_u16_reply(self.eagain_retry_ms))
        return None

    @staticmethod
    def _validate_open_options(flags, mode):
        if flags & ~ALLOWED_OPEN_FLAGS:
            return False
        access = flags & O_ACCMODE
        if access not in (O_RDONLY, O_WRONLY, O_RDWR):
            return False
        if (flags & WRITE_ONLY_FLAGS) and access == O_RDONLY:
            return False
        if mode > 0o7777:
            return False
        return True

    @staticmethod
    def _mode_readable(node):
        return bool(node.mode & 0o400)

    @staticmethod
    def _mode_writable(node):
        return bool(node.mode & 0o200)

    def _open(self, req, session):
        p = decode_open_payload(req.payload)
        if not self._validate_open_options(p.flags, p.mode):
            return self._response(req, ERR_EINVAL)
        path, err = self._resolve(session, p.path)
        if err:
            return self._response(req, err)
        flags = p.flags
        access = flags & O_ACCMODE
        writable = access in (O_WRONLY, O_RDWR)
        node = self.fs.nodes.get(path)
        if node is not None and node.is_dir:
            return self._response(req, ERR_EISDIR)
        if node is None:
            if not (flags & O_CREAT):
                return self._response(req, ERR_ENOENT)
            parent = path.rsplit("/", 1)[0] or "/"
            pnode = self.fs.nodes.get(parent)
            if pnode is None:
                return self._response(req, ERR_ENOENT)
            if not pnode.is_dir:
                return self._response(req, ERR_ENOTDIR)
            if not self._mode_writable(pnode):
                return self._response(req, ERR_EACCES)
            node = _Node(False, bytearray(), S_IFREG | p.mode, 0, 0,
                         self.fs.clock, self.fs.clock, self.fs.clock)
            self.fs.nodes[path] = node
        else:
            if (flags & O_CREAT) and (flags & O_EXCL):
                return self._response(req, ERR_EEXIST)
            if writable and not self._mode_writable(node):
                return self._response(req, ERR_EACCES)
            if (access == O_RDONLY) and not self._mode_readable(node):
                return self._response(req, ERR_EACCES)
        if flags & O_TRUNC:
            if not writable:
                return self._response(req, ERR_EINVAL)
            node.data = bytearray()
            node.mtime = node.ctime = self.fs.clock
        if len(session.fds) >= MAX_FDS:
            return self._response(req, ERR_EMFILE)
        fd = 0
        while fd in session.fds:
            fd += 1
        session.fds[fd] = _OpenFile(path, flags, p.mode, 0)
        return self._response(req, ERR_OK, bytes([fd]))

    def _read(self, req, session):
        p = decode_read_payload(req.payload)
        of = session.fds.get(p.fd)
        if of is None:
            return self._response(req, ERR_EBADFD)
        if not of.readable:
            return self._response(req, ERR_EBADF)
        node = self.fs.nodes.get(of.node_path)
        if node is None or node.is_dir:
            return self._response(req, ERR_EBADFD)
        want = min(p.count, MAX_IO_BYTES)
        if want == 0 or of.pos >= len(node.data):
            return self._response(req, ERR_EOF)
        chunk = bytes(node.data[of.pos:of.pos + want])
        of.pos += len(chunk)
        node.atime = self.fs.clock
        return self._response(req, ERR_OK, encode_read_reply(chunk))

    def _write(self, req, session):
        p = decode_write_payload(req.payload)
        of = session.fds.get(p.fd)
        if of is None:
            return self._response(req, ERR_EBADFD)
        if not of.writable:
            return self._response(req, ERR_EBADF)
        node = self.fs.nodes.get(of.node_path)
        if node is None or node.is_dir:
            return self._response(req, ERR_EBADFD)
        if of.flags & O_APPEND:
            of.pos = len(node.data)
        if of.pos > len(node.data):
            node.data.extend(b"\x00" * (of.pos - len(node.data)))
        node.data[of.pos:of.pos + len(p.data)] = p.data
        of.pos += len(p.data)
        node.mtime = node.ctime = self.fs.clock
        return self._response(req, ERR_OK, encode_u16_reply(len(p.data)))

    def _lseek(self, req, session):
        p = decode_lseek_payload(req.payload)
        of = session.fds.get(p.fd)
        if of is None:
            return self._response(req, ERR_EBADFD)
        node = self.fs.nodes.get(of.node_path)
        if node is None or node.is_dir:
            return self._response(req, ERR_EBADFD)
        if p.whence == SEEK_SET:
            base = 0
        elif p.whence == SEEK_CUR:
            base = of.pos
        else:
            base = len(node.data)
        pos = base + p.offset
        if pos < 0 or pos > 0xFFFFFFFF:
            return self._response(req, ERR_EINVAL)
        of.pos = pos
        return self._response(req, ERR_OK, encode_lseek_reply(pos))

    def _close(self, req, session):
        fd = decode_fd_payload(req.payload, "fd")
        if fd not in session.fds:
            return self._response(req, ERR_EBADFD)
        del session.fds[fd]
        return self._response(req, ERR_OK)

    def _stat(self, req, session):
        path = decode_path_payload(req.payload, "path")
        path, err = self._resolve(session, path)
        if err:
            return self._response(req, err)
        node = self.fs.nodes.get(path)
        if node is None:
            return self._response(req, ERR_ENOENT)
        return self._response(req, ERR_OK, encode_stat_payload(node.stat()))

    def _parent_of(self, path):
        return path.rsplit("/", 1)[0] or "/"

    def _mkdir(self, req, session):
        path = decode_path_payload(req.payload, "path")
        path, err = self._resolve(session, path)
        if err:
            return self._response(req, err)
        if path in self.fs.nodes:
            return self._response(req, ERR_EEXIST)
        parent = self.fs.nodes.get(self._parent_of(path))
        if parent is None:
            return self._response(req, ERR_ENOENT)
        if not parent.is_dir:
            return self._response(req, ERR_ENOTDIR)
        if not self._mode_writable(parent):
            return self._response(req, ERR_EACCES)
        self.fs.nodes[path] = _Node(
            True, bytearray(), S_IFDIR | 0o755, 0, 0,
            self.fs.clock, self.fs.clock, self.fs.clock)
        return self._response(req, ERR_OK)

    def _rmdir(self, req, session):
        path = decode_path_payload(req.payload, "path")
        path, err = self._resolve(session, path)
        if err:
            return self._response(req, err)
        if path == "/":
            return self._response(req, ERR_EINVAL)
        node = self.fs.nodes.get(path)
        if node is None:
            return self._response(req, ERR_ENOENT)
        if not node.is_dir:
            return self._response(req, ERR_ENOTDIR)
        if self.fs.children(path):
            return self._response(req, ERR_ENOTEMPTY)
        del self.fs.nodes[path]
        return self._response(req, ERR_OK)

    def _unlink(self, req, session):
        path = decode_path_payload(req.payload, "path")
        path, err = self._resolve(session, path)
        if err:
            return self._response(req, err)
        node = self.fs.nodes.get(path)
        if node is None:
            return self._response(req, ERR_ENOENT)
        if node.is_dir:
            return self._response(req, ERR_EISDIR)
        del self.fs.nodes[path]
        return self._response(req, ERR_OK)

    def _chmod(self, req, session):
        p = decode_chmod_payload(req.payload)
        path, err = self._resolve(session, p.path)
        if err:
            return self._response(req, err)
        node = self.fs.nodes.get(path)
        if node is None:
            return self._response(req, ERR_ENOENT)
        node.mode = (node.mode & S_IFMT) | (p.mode & 0o777)
        node.ctime = self.fs.clock
        return self._response(req, ERR_OK)

    def _rename(self, req, session):
        p = decode_rename_payload(req.payload)
        old, err = self._resolve(session, p.old_path)
        if err:
            return self._response(req, err)
        new, err = self._resolve(session, p.new_path)
        if err:
            return self._response(req, err)
        if old == "/" or new == "/":
            return self._response(req, ERR_EINVAL)
        node = self.fs.nodes.get(old)
        if node is None:
            return self._response(req, ERR_ENOENT)
        if old == new:
            return self._response(req, ERR_OK)
        if node.is_dir and (new == old or new.startswith(old + "/")):
            return self._response(req, ERR_EINVAL)
        parent = self.fs.nodes.get(self._parent_of(new))
        if parent is None:
            return self._response(req, ERR_ENOENT)
        if not parent.is_dir:
            return self._response(req, ERR_ENOTDIR)
        dest = self.fs.nodes.get(new)
        if dest is not None:
            if node.is_dir and not dest.is_dir:
                return self._response(req, ERR_ENOTDIR)
            if not node.is_dir and dest.is_dir:
                return self._response(req, ERR_EISDIR)
            if dest.is_dir and self.fs.children(new):
                return self._response(req, ERR_ENOTEMPTY)
            del self.fs.nodes[new]
        moving = [k for k in self.fs.nodes
                  if k == old or k.startswith(old + "/")]
        remapped = {}
        for key in moving:
            remapped[new + key[len(old):]] = self.fs.nodes.pop(key)
        self.fs.nodes.update(remapped)
        node.mtime = node.ctime = self.fs.clock

        def _remap(pth):
            if pth == old:
                return new
            if pth.startswith(old + "/"):
                return new + pth[len(old):]
            return pth

        for sess in self.sessions.values():
            for of in sess.fds.values():
                of.node_path = _remap(of.node_path)
            for dh in sess.dirs.values():
                dh.path = _remap(dh.path)
        return self._response(req, ERR_OK)

    def _telldir(self, req, session):
        handle = decode_fd_payload(req.payload, "dir handle")
        dh = session.dirs.get(handle)
        if dh is None:
            return self._response(req, ERR_EBADF)
        return self._response(req, ERR_OK, encode_lseek_reply(dh.cursor))

    def _size_free(self, req, session):
        # tnfsd ignores the request payload for device commands.
        total = self.fs.capacity_bytes
        free = self.fs.free_bytes()
        if req.cmd == CMD_SIZE:
            return self._response(
                req, ERR_OK, encode_lseek_reply((total >> 10) & 0xFFFFFFFF))
        if req.cmd == CMD_SIZEBYTES:
            return self._response(req, ERR_OK, encode_u64_reply(total))
        if req.cmd == CMD_FREE:
            return self._response(
                req, ERR_OK, encode_lseek_reply((free >> 10) & 0xFFFFFFFF))
        return self._response(req, ERR_OK, encode_u64_reply(free))

    def _raw_dir_names(self, path):
        names = []
        for name in self.fs.children(path):
            names.append(name)
        return names

    @staticmethod
    def _entry_flags(name, is_dir):
        flags = TNFS_DIRENTRY_DIR if is_dir else 0
        if name.startswith("."):
            flags |= TNFS_DIRENTRY_HIDDEN
        if name in (".", ".."):
            flags |= TNFS_DIRENTRY_SPECIAL
        return flags

    def _dir_entries_for(self, session, path, diropt, dirsort, max_results,
                         wildcard):
        """Return filtered/sorted [(name, ReaddirxEntry, is_dir)] list."""
        if diropt & ~SUPPORTED_DIROPT_MASK:
            raise ValueError("unsupported diropt")
        if dirsort & ~SUPPORTED_DIRSORT_MASK:
            raise ValueError("unsupported dirsort")
        base = path.rstrip("/") or "/"
        raw_names = [".", ".."] + self._raw_dir_names(path)
        children = []
        for name in raw_names:
            if name == ".":
                child = path
            elif name == "..":
                child = base.rsplit("/", 1)[0] or "/"
            else:
                child = (path.rstrip("/") + "/" + name) if path != "/" \
                    else "/" + name
            node = self.fs.nodes.get(child)
            if node is None:
                continue
            is_dir = node.is_dir
            flags = self._entry_flags(name, is_dir)
            # Wildcard applies to files by default; DIR_PATTERN extends it.
            if wildcard:
                if (diropt & TNFS_DIROPT_DIR_PATTERN) or not is_dir:
                    if not _wildcard_match(wildcard, name):
                        continue
            if not (diropt & TNFS_DIROPT_NO_SKIPHIDDEN) and \
                    (flags & TNFS_DIRENTRY_HIDDEN):
                continue
            if not (diropt & TNFS_DIROPT_NO_SKIPSPECIAL) and \
                    (flags & TNFS_DIRENTRY_SPECIAL):
                continue
            if (diropt & TNFS_DIROPT_NO_FOLDERS) and is_dir:
                continue
            st = node.stat()
            ent = ReaddirxEntry(flags, st.size, st.mtime, st.ctime, name)
            children.append((name, ent, is_dir))
            if max_results > 0 and len(children) >= max_results:
                break
        if not (dirsort & TNFS_DIRSORT_NONE):
            if dirsort & TNFS_DIRSORT_SIZE:
                primary = lambda item: item[1].size
            elif dirsort & TNFS_DIRSORT_MODIFIED:
                primary = lambda item: item[1].mtime
            elif dirsort & TNFS_DIRSORT_CASE:
                primary = lambda item: item[0]
            else:
                primary = lambda item: (item[0].lower(), item[0])
            reverse = bool(dirsort & TNFS_DIRSORT_DESCENDING)
            if dirsort & (TNFS_DIRSORT_SIZE | TNFS_DIRSORT_MODIFIED):
                key = lambda item: (primary(item), item[0].lower(), item[0])
            else:
                key = primary
            if not (diropt & TNFS_DIROPT_NO_FOLDERSFIRST):
                dirs = [x for x in children if x[2]]
                files = [x for x in children if not x[2]]
                dirs.sort(key=key, reverse=reverse)
                files.sort(key=key, reverse=reverse)
                children = dirs + files
            else:
                children.sort(key=key, reverse=reverse)
        return children

    def _opendir(self, req, session):
        path = decode_path_payload(req.payload, "path")
        path, err = self._resolve(session, path)
        if err:
            return self._response(req, err)
        node = self.fs.nodes.get(path)
        if node is None:
            return self._response(req, ERR_ENOENT)
        if not node.is_dir:
            return self._response(req, ERR_ENOTDIR)
        if len(session.dirs) >= MAX_DIR_HANDLES:
            return self._response(req, ERR_EMFILE)
        handle = 0
        while handle in session.dirs:
            handle += 1
        names = [".", ".."] + self._raw_dir_names(path)
        session.dirs[handle] = _DirHandle(path, False, names, [], 0)
        return self._response(req, ERR_OK, bytes([handle]))

    def _readdir(self, req, session):
        handle = decode_fd_payload(req.payload, "dir handle")
        dh = session.dirs.get(handle)
        if dh is None:
            return self._response(req, ERR_EBADF)
        if dh.extended:
            names = [e.name for e in dh.entries]
        else:
            names = dh.names
        if dh.cursor >= len(names):
            return self._response(req, ERR_EOF)
        name = names[dh.cursor]
        dh.cursor += 1
        return self._response(req, ERR_OK, encode_readdir_reply(name))

    def _closedir(self, req, session):
        handle = decode_fd_payload(req.payload, "dir handle")
        if handle not in session.dirs:
            return self._response(req, ERR_EBADF)
        del session.dirs[handle]
        return self._response(req, ERR_OK)

    def _opendirx(self, req, session):
        p = decode_opendirx_payload(req.payload)
        if (p.diropt & ~SUPPORTED_DIROPT_MASK) or \
                (p.dirsort & ~SUPPORTED_DIRSORT_MASK):
            return self._response(req, ERR_EINVAL)
        path, err = self._resolve(session, p.path)
        if err:
            return self._response(req, err)
        node = self.fs.nodes.get(path)
        if node is None:
            return self._response(req, ERR_ENOENT)
        if not node.is_dir:
            return self._response(req, ERR_ENOTDIR)
        children = self._dir_entries_for(session, path, p.diropt, p.dirsort,
                                         p.max_results, p.wildcard)
        if len(session.dirs) >= MAX_DIR_HANDLES:
            return self._response(req, ERR_EMFILE)
        handle = 0
        while handle in session.dirs:
            handle += 1
        entries = [x[1] for x in children]
        session.dirs[handle] = _DirHandle(path, True, [e.name for e in entries],
                                          entries, 0)
        return self._response(req, ERR_OK, encode_opendir_reply(handle,
                                                                len(entries)))

    def _readdirx(self, req, session):
        p = decode_readdirx_payload(req.payload)
        dh = session.dirs.get(p.handle)
        if dh is None or not dh.extended:
            return self._response(req, ERR_EBADF if dh is None else ERR_EINVAL)
        if dh.cursor >= len(dh.entries):
            return self._response(req, ERR_EOF)
        pos = dh.cursor
        chosen = []
        used = 4  # count u8 + dir_status u8 + dirpos u16le
        max_count = p.count if p.count != 0 else 0xFF
        while dh.cursor < len(dh.entries) and len(chosen) < max_count:
            ent = dh.entries[dh.cursor]
            need = 14 + len(ent.name.encode("utf-8"))
            if used + need > MAX_PAYLOAD_BYTES:
                break
            chosen.append(ent)
            used += need
            dh.cursor += 1
        if not chosen:
            return self._response(req, ERR_E2BIG)
        dir_status = TNFS_DIRSTATUS_EOF if dh.cursor >= len(dh.entries) else 0
        reply = ReaddirxReply(len(chosen), dir_status, pos, tuple(chosen))
        return self._response(req, ERR_OK, encode_readdirx_reply(reply))

    def process(self, packet, peer=None):
        """Handle one UDP datagram; return response bytes (or raise codec error)."""
        if peer is None:
            peer = ("direct", 0)
        req = decode_request(packet)
        if req.cmd == CMD_MOUNT:
            return self._mount(req, peer)
        with self._lock:
            session = self._session(peer, req.conn_id)
            if session is None:
                return self._response(req, ERR_EBADSESSION)
            if req.cmd not in SUPPORTED_COMMANDS:
                return self._response(req, ERR_ENOSYS)
            eagain = self._maybe_eagain(req)
            if eagain is not None:
                return eagain
            if req.cmd == CMD_UMOUNT:
                if req.payload:
                    raise TnfsCodecError("UMOUNT takes no payload")
                del self.sessions[(peer, req.conn_id)]
                return self._response(req, ERR_OK)
            if req.cmd == CMD_OPEN:
                return self._open(req, session)
            if req.cmd == CMD_READ:
                return self._read(req, session)
            if req.cmd == CMD_WRITE:
                return self._write(req, session)
            if req.cmd == CMD_CLOSE:
                return self._close(req, session)
            if req.cmd == CMD_LSEEK:
                return self._lseek(req, session)
            if req.cmd == CMD_STAT:
                return self._stat(req, session)
            if req.cmd == CMD_OPENDIR:
                return self._opendir(req, session)
            if req.cmd == CMD_READDIR:
                return self._readdir(req, session)
            if req.cmd == CMD_CLOSEDIR:
                return self._closedir(req, session)
            if req.cmd == CMD_OPENDIRX:
                return self._opendirx(req, session)
            if req.cmd == CMD_READDIRX:
                return self._readdirx(req, session)
            if req.cmd == CMD_MKDIR:
                return self._mkdir(req, session)
            if req.cmd == CMD_RMDIR:
                return self._rmdir(req, session)
            if req.cmd == CMD_UNLINK:
                return self._unlink(req, session)
            if req.cmd == CMD_CHMOD:
                return self._chmod(req, session)
            if req.cmd == CMD_RENAME:
                return self._rename(req, session)
            if req.cmd == CMD_TELLDIR:
                return self._telldir(req, session)
            if req.cmd in (CMD_SIZE, CMD_FREE, CMD_SIZEBYTES, CMD_FREEBYTES):
                return self._size_free(req, session)
        return self._response(req, ERR_ENOSYS)

    # ---- UDP loopback server ----
    def start(self, host=DEFAULT_HOST, port=0):
        if self._sock is not None:
            raise RuntimeError("server already started")
        if host != "127.0.0.1":
            raise ValueError("oracle server binds loopback 127.0.0.1 only")
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.bind((host, port))
        sock.settimeout(0.02)
        self._sock = sock
        self.port = sock.getsockname()[1]
        self._stop = threading.Event()

        def loop():
            while not self._stop.is_set():
                try:
                    data, addr = sock.recvfrom(MAX_MESSAGE_BYTES + 64)
                except socket.timeout:
                    continue
                except OSError:
                    break
                try:
                    reply = self.process(data, peer=addr)
                except TnfsCodecError:
                    continue
                if reply is not None:
                    try:
                        sock.sendto(reply, addr)
                    except OSError:
                        break

        self._thread = threading.Thread(target=loop, name="tnfs-oracle",
                                        daemon=True)
        self._thread.start()
        return self.port

    def stop(self):
        self._stop.set() if self._stop is not None else None
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        if self._thread is not None:
            self._thread.join(timeout=1.0)
            self._thread = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.stop()


# ---- UDP client -----------------------------------------------------------

class TnfsOracleClient:
    """Reference TNFS UDP client (stdlib socket; loopback tests only)."""

    def __init__(self, host=DEFAULT_HOST, port=DEFAULT_PORT, timeout=1.0,
                 retries=2, sock=None):
        self.host = validate_host(host)
        self.port = _plain_int(port, 1, 65535, "port")
        if isinstance(timeout, bool):
            raise TnfsCodecError(
                "timeout must be finite and in (0, %g] seconds" % MAX_TIMEOUT)
        try:
            timeout_value = float(timeout)
        except (TypeError, ValueError, OverflowError) as exc:
            raise TnfsCodecError(
                "timeout must be finite and in (0, %g] seconds" % MAX_TIMEOUT) from exc
        if (timeout_value != timeout_value or
                not (0.0 < timeout_value <= MAX_TIMEOUT)):
            raise TnfsCodecError(
                "timeout must be finite and in (0, %g] seconds: %r" % (
                    MAX_TIMEOUT, timeout))
        self.timeout = timeout_value
        self.retries = _plain_int(retries, 0, 20, "retries")
        self.sock = sock
        self._owns_sock = sock is None
        self.seq = 0
        self.session = None
        self.version = None
        self.retry_ms = None

    def close(self):
        if self.sock is not None and self._owns_sock:
            self.sock.close()
        self.sock = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def _ensure_sock(self):
        if self.sock is None:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.settimeout(self.timeout)
            self.sock = s
            self._owns_sock = True

    def _call(self, cmd, payload=b"", conn_id=None, allow_any_conn=False,
              eagain_retries=2):
        self._ensure_sock()
        cid = (self.session if conn_id is None and self.session is not None
               else (0 if conn_id is None else conn_id))
        seq = self.seq
        self.seq = (self.seq + 1) & 0xFF
        pkt = encode_request(cid, seq, cmd, payload)
        attempts = 0
        eagain_left = eagain_retries
        last_exc = None
        while attempts <= self.retries:
            try:
                self.sock.sendto(pkt, (self.host, self.port))
            except OSError as exc:
                last_exc = exc
                attempts += 1
                continue
            deadline = time.monotonic() + self.timeout
            eagain = False
            while True:
                remain = deadline - time.monotonic()
                if remain <= 0:
                    break
                self.sock.settimeout(remain)
                try:
                    data, _ = self.sock.recvfrom(MAX_MESSAGE_BYTES + 64)
                except socket.timeout:
                    break
                except OSError as exc:
                    last_exc = exc
                    break
                try:
                    resp = decode_response(data)
                except TnfsCodecError:
                    continue
                if resp.seq != seq or resp.cmd != cmd:
                    continue
                if not allow_any_conn and resp.conn_id != cid:
                    continue
                if resp.status == ERR_EAGAIN and eagain_left > 0:
                    eagain_left -= 1
                    try:
                        wait_ms = decode_u16_reply(resp.payload)
                    except TnfsCodecError:
                        wait_ms = 0
                    if wait_ms:
                        time.sleep(min(wait_ms, 50) / 1000.0)
                    eagain = True
                    break
                if resp.status != ERR_OK:
                    raise TnfsStatusError(resp.status, cmd, resp.payload)
                return resp
            if eagain:
                # Backoff over: resend the identical packet (same seq).
                continue
            attempts += 1
        raise TnfsTransportError(
            "no response to TNFS %s after %d attempt(s): %s" % (
                COMMAND_NAMES.get(cmd, hex(cmd)), self.retries + 1,
                last_exc))

    def mount(self, mountpoint="/", version=PROTOCOL_VERSION, user="",
              password=""):
        payload = encode_mount_payload(mountpoint, user, password, version)
        # MOUNT's request conn id is zero; response succeeds with new sid.
        self.seq = 0
        resp = self._call(CMD_MOUNT, payload, conn_id=0, allow_any_conn=True)
        sid = resp.conn_id
        if sid == 0:
            raise TnfsCodecError("MOUNT succeeded with session id 0")
        version, retry_ms = decode_mount_reply(resp.payload)
        self.session = sid
        self.version = version
        self.retry_ms = retry_ms
        return {"session": sid, "version": version, "retry_ms": retry_ms}

    def umount(self):
        if self.session is None:
            raise TnfsStatusError(ERR_EBADSESSION, CMD_UMOUNT)
        try:
            self._call(CMD_UMOUNT)
        finally:
            self.session = None
            self.version = None
            self.retry_ms = None

    def open(self, path, flags=O_RDONLY, mode=0o644):
        resp = self._call(CMD_OPEN, encode_open_payload(flags, mode, path))
        fd = decode_fd_payload(resp.payload, "fd")
        return fd

    def read(self, fd, count=MAX_IO_BYTES):
        count = _plain_int(count, 0, MAX_IO_BYTES, "read count")
        try:
            resp = self._call(CMD_READ, encode_read_payload(fd, count))
        except TnfsStatusError as exc:
            if exc.status == ERR_EOF:
                return b""
            raise
        return decode_read_reply(resp.payload)

    def read_all(self, fd, chunk=MAX_IO_BYTES, max_bytes=MAX_READ_BYTES):
        chunk = _plain_int(chunk, 1, MAX_IO_BYTES, "read chunk")
        max_bytes = _plain_int(max_bytes, 1, MAX_READ_BYTES, "read max_bytes")
        out = bytearray()
        while True:
            part = self.read(fd, chunk)
            if not part:
                return bytes(out)
            if len(out) + len(part) > max_bytes:
                raise TnfsCodecError(
                    "read exceeds max_bytes (%d)" % max_bytes)
            out += part

    def write(self, fd, data):
        resp = self._call(CMD_WRITE, encode_write_payload(fd, data))
        return decode_u16_reply(resp.payload, "WRITE reply")

    def lseek(self, fd, offset, whence=SEEK_SET):
        resp = self._call(CMD_LSEEK, encode_lseek_payload(fd, offset, whence))
        return decode_lseek_reply(resp.payload)

    def close_file(self, fd):
        self._call(CMD_CLOSE, encode_fd_payload(fd, "fd"))

    def stat(self, path):
        resp = self._call(CMD_STAT, encode_path_payload(path))
        return decode_stat_payload(resp.payload)

    def mkdir(self, path):
        self._call(CMD_MKDIR, encode_path_payload(path))

    def rmdir(self, path):
        self._call(CMD_RMDIR, encode_path_payload(path))

    def unlink(self, path):
        self._call(CMD_UNLINK, encode_path_payload(path))

    def chmod(self, path, mode):
        self._call(CMD_CHMOD, encode_chmod_payload(mode, path))

    def rename(self, old_path, new_path):
        self._call(CMD_RENAME, encode_rename_payload(old_path, new_path))

    def telldir(self, handle):
        """Return the oracle dir cursor index (real tnfsd: opaque cookie)."""
        resp = self._call(CMD_TELLDIR,
                          encode_fd_payload(handle, "dir handle"))
        return decode_lseek_reply(resp.payload)

    def size(self, by_bytes=False):
        if by_bytes:
            resp = self._call(CMD_SIZEBYTES)
            return decode_u64_reply(resp.payload, "SIZEBYTES reply")
        resp = self._call(CMD_SIZE)
        return decode_lseek_reply(resp.payload)

    def free(self, by_bytes=False):
        if by_bytes:
            resp = self._call(CMD_FREEBYTES)
            return decode_u64_reply(resp.payload, "FREEBYTES reply")
        resp = self._call(CMD_FREE)
        return decode_lseek_reply(resp.payload)

    def opendir(self, path):
        resp = self._call(CMD_OPENDIR, encode_path_payload(path))
        return decode_opendir_reply(resp.payload)

    def readdir(self, handle):
        try:
            resp = self._call(CMD_READDIR, encode_fd_payload(handle,
                                                             "dir handle"))
        except TnfsStatusError as exc:
            if exc.status == ERR_EOF:
                return None
            raise
        return decode_readdir_reply(resp.payload)

    def closedir(self, handle):
        self._call(CMD_CLOSEDIR, encode_fd_payload(handle, "dir handle"))

    def opendirx(self, path, diropt=0, dirsort=0, max_results=0,
                 wildcard=""):
        payload = encode_opendirx_payload(diropt, dirsort, max_results,
                                          wildcard, path)
        resp = self._call(CMD_OPENDIRX, payload)
        return decode_opendirx_reply(resp.payload)

    def readdirx(self, handle, count=0):
        resp = self._call(CMD_READDIRX,
                          encode_readdirx_payload(handle, count))
        return decode_readdirx_reply(resp.payload)

    def listdir(self, path, **opts):
        handle = self.opendir(path)
        out = []
        try:
            while True:
                name = self.readdir(handle)
                if name is None:
                    return out
                if len(out) >= MAX_DIR_ENTRIES:
                    raise TnfsCodecError(
                        "directory exceeds MAX_DIR_ENTRIES (%d)" % MAX_DIR_ENTRIES)
                out.append(name)
        finally:
            self.closedir(handle)

    def listdirx(self, path, diropt=0, dirsort=0, max_results=0,
                 wildcard="", batch=0):
        handle, count = self.opendirx(path, diropt, dirsort, max_results,
                                      wildcard)
        out = []
        pages = 0
        try:
            while True:
                pages += 1
                if pages > MAX_DIR_PAGES:
                    raise TnfsCodecError(
                        "directory exceeds MAX_DIR_PAGES (%d)" % MAX_DIR_PAGES)
                try:
                    reply = self.readdirx(handle, batch)
                except TnfsStatusError as exc:
                    if exc.status == ERR_EOF:
                        break
                    raise
                if len(out) + len(reply.entries) > MAX_DIR_ENTRIES:
                    raise TnfsCodecError(
                        "directory exceeds MAX_DIR_ENTRIES (%d)" % MAX_DIR_ENTRIES)
                out.extend(reply.entries)
                if reply.dir_status & TNFS_DIRSTATUS_EOF:
                    break
            return handle, count, out
        finally:
            self.closedir(handle)


# ---- vector replay / self-test -------------------------------------------

def _vector_server(setup=None, server_opts=None):
    fs = TnfsInMemoryFs()
    fs.apply_setup(setup)
    opts = dict(server_opts or {})
    if "credentials" in opts and isinstance(opts["credentials"], dict):
        opts["credentials"] = dict(opts["credentials"])
    if "protocol_version" in opts:
        opts["protocol_version"] = tuple(opts["protocol_version"])
    return TnfsOracleServer(fs, **opts)


def replay_vector(vector):
    """Replay one {setup, server_opts, steps} vector; return list of actual hex/errors."""
    server = _vector_server(vector.get("setup"), vector.get("server_opts"))
    peer = ("vector", 0)
    actual = []
    for step in vector["steps"]:
        req = bytes.fromhex(step["request_hex"])
        if "expect_codec_error" in step:
            try:
                server.process(req, peer=peer)
                raise AssertionError("vector %r step expected codec error" %
                                     vector["name"])
            except TnfsCodecError as exc:
                msg = str(exc)
                if step["expect_codec_error"] not in msg:
                    raise AssertionError(
                        "vector %r codec error %r lacks %r" %
                        (vector["name"], msg, step["expect_codec_error"]))
                actual.append({"codec_error": msg})
                continue
        resp = server.process(req, peer=peer)
        actual.append({"response_hex": resp.hex()})
        if "expect_status" in step:
            parsed = decode_response(resp)
            want = step["expect_status"]
            if isinstance(want, str):
                want_code = getattr(sys.modules[__name__], "ERR_" + want)
            else:
                want_code = int(want)
            if parsed.status != want_code:
                raise AssertionError(
                    "vector %r status %d (%s) != %s" % (
                        vector["name"], parsed.status,
                        status_name(parsed.status), want))
        if "expect_hex" in step and resp.hex() != step["expect_hex"]:
            raise AssertionError("vector %r response mismatch:\n got %s\nwant %s" % (
                vector["name"], resp.hex(), step["expect_hex"]))
    return actual


def validate_vectors_document(doc):
    if not isinstance(doc, dict):
        raise TnfsCodecError("vectors document must be an object")
    if doc.get("schema") != SCHEMA_VECTORS:
        raise TnfsCodecError("vectors schema mismatch: %r" % doc.get("schema"))
    for side in ("good", "bad"):
        vectors = doc.get(side)
        if not isinstance(vectors, list) or not vectors:
            raise TnfsCodecError("vectors.%s must be a non-empty list" % side)
        for i, vec in enumerate(vectors):
            if not isinstance(vec, dict) or not isinstance(vec.get("name"), str):
                raise TnfsCodecError("vectors.%s[%d] missing name" % (side, i))
            steps = vec.get("steps")
            if not isinstance(steps, list) or not steps:
                raise TnfsCodecError("vectors.%s[%d] missing steps" % (side, i))
            for j, step in enumerate(steps):
                if not isinstance(step, dict) or "request_hex" not in step:
                    raise TnfsCodecError("bad step %s/%d/%d" % (side, i, j))
                try:
                    raw = bytes.fromhex(step["request_hex"])
                except ValueError as exc:
                    raise TnfsCodecError("bad request_hex %s/%d/%d: %s" % (
                        side, i, j, exc)) from exc
                if side == "good" and len(raw) > MAX_MESSAGE_BYTES:
                    raise TnfsCodecError("good vector request too large (%d)" % len(raw))
                if len(raw) > 4096:
                    raise TnfsCodecError("vector request unreasonably large")
                if side == "good" and "expect_hex" not in step:
                    raise TnfsCodecError("good vector step lacks expect_hex")
                if side == "bad":
                    if not ("expect_status" in step or
                            "expect_codec_error" in step or
                            "expect_hex" in step):
                        raise TnfsCodecError(
                            "bad vector step lacks expected outcome")
                if "expect_hex" in step:
                    try:
                        bytes.fromhex(step["expect_hex"])
                    except ValueError as exc:
                        raise TnfsCodecError("bad expect_hex: %s" % exc) from exc
    return doc


def validate_vectors_file(path):
    with open(path, "r", encoding="utf-8") as fh:
        doc = json.load(fh)
    return validate_vectors_document(doc)


def _demo():
    fs = TnfsInMemoryFs()
    fs.add_file("/HELLO.TXT", b"hello tnfs\n", mtime=1700000000)
    fs.add_file("/DIR/A.TXT", b"alpha", mtime=1700000001)
    fs.add_dir("/DIR/SUB")
    server = TnfsOracleServer(fs)
    port = server.start()
    try:
        with TnfsOracleClient("127.0.0.1", port, timeout=1.0) as c:
            m = c.mount(version=(1, 2), user="", password="")
            st = c.stat("/HELLO.TXT")
            fd = c.open("/HELLO.TXT", O_RDONLY)
            data = c.read_all(fd)
            c.close_file(fd)
            h, total, entries = c.listdirx("/DIR")
            c.umount()
            return {
                "schema": SCHEMA_ORACLE,
                "mount": {"session": m["session"],
                          "version": list(m["version"]),
                          "retry_ms": m["retry_ms"]},
                "stat": {"mode": st.mode, "size": st.size,
                         "is_dir": st.is_dir},
                "read_hex": data.hex(),
                "read_text": data.decode("utf-8"),
                "dir_handle": h,
                "dir_count": total,
                "dir_entries": [e.name for e in entries],
            }
    finally:
        server.stop()


def _self_test():
    checks = []

    def check(cond, label):
        if not cond:
            raise AssertionError("self-test failed: " + label)
        checks.append(label)

    # Known-good minimal UDP round trip.
    fs = TnfsInMemoryFs()
    fs.add_file("/A.TXT", b"abc", mtime=1700000000)
    fs.add_dir("/D")
    server = TnfsOracleServer(fs)
    port = server.start()
    try:
        with TnfsOracleClient("127.0.0.1", port, timeout=2.0) as c:
            m = c.mount(version=(1, 2))
            check(m == {"session": 1, "version": (1, 3), "retry_ms": 1000},
                  "known-good MOUNT 1.2 -> 1.3/retry 1000")
            st = c.stat("/A.TXT")
            check(st.size == 3 and st.is_file and st.mode == 0o100644,
                  "known-good STAT exact mode/size")
            h, total, entries = c.listdirx("/")
            check(h == 0 and total == 2 and
                  [e.name for e in entries] == ["D", "A.TXT"],
                  "known-good OPENDIRX default order")
            fd = c.open("/A.TXT")
            check(c.read_all(fd) == b"abc", "known-good READ data/EOF")
            try:
                c.open("/NOPE.TXT")
                raise AssertionError("missing file open unexpectedly succeeded")
            except TnfsStatusError as exc:
                check(exc.status == ERR_ENOENT, "known-bad OPEN missing ENOENT")
            c.close_file(fd)
            c.mkdir("/NEWDIR")
            check(c.stat("/NEWDIR").is_dir, "known-good MKDIR")
            dh = c.opendir("/NEWDIR")
            check(c.telldir(dh) == 0, "known-good TELLDIR fresh cursor 0")
            c.closedir(dh)
            c.rename("/A.TXT", "/B.TXT")
            check(c.read_all(c.open("/B.TXT")) == b"abc",
                  "known-good RENAME preserves data")
            c.chmod("/B.TXT", 0o600)
            check(c.stat("/B.TXT").mode == 0o100600,
                  "known-good CHMOD mode")
            check(c.size(by_bytes=True) == DEFAULT_CAPACITY_BYTES and
                  c.free(by_bytes=True) ==
                  DEFAULT_CAPACITY_BYTES - len(b"abc"),
                  "known-good SIZE/FREE bytes")
            check(c.size() == DEFAULT_CAPACITY_BYTES >> 10,
                  "known-good SIZE KiB")
            c.unlink("/B.TXT")
            c.rmdir("/NEWDIR")
            check(c.free(by_bytes=True) == DEFAULT_CAPACITY_BYTES,
                  "known-good UNLINK/RMDIR reclaim space")
            c.umount()
            check(c.session is None, "known-good UMOUNT clears session")
    finally:
        server.stop()

    # Known-bad: bad version, bad credentials, unknown command, bad fd.
    server = TnfsOracleServer(fs, credentials={"alice": "secret"})
    pkt = encode_request(0, 0, CMD_MOUNT,
                         encode_mount_payload("/", "alice", "wrong",
                                              (1, 2)))
    resp = decode_response(server.process(pkt))
    check(resp.status == ERR_EACCES, "known-bad MOUNT credential EACCES")
    pkt = encode_request(0, 0, CMD_MOUNT,
                         encode_mount_payload("/", "", "", (2, 0)))
    resp = decode_response(server.process(pkt))
    check(resp.status == ERR_EPROTO, "known-bad MOUNT version EPROTO")
    good_mount = server.process(encode_request(
        0, 0, CMD_MOUNT, encode_mount_payload("/", "alice", "secret",
                                              (1, 3))))
    sid = decode_response(good_mount).conn_id
    check(sid == 1, "known-good authenticated MOUNT session 1")
    resp = decode_response(server.process(
        encode_request(sid, 1, 0x7F), peer=("direct", 0)))
    check(resp.status == ERR_ENOSYS, "known-bad unknown command ENOSYS")
    resp = decode_response(server.process(
        encode_request(sid, 2, CMD_READ, encode_read_payload(3, 4)),
        peer=("direct", 0)))
    check(resp.status == ERR_EBADFD, "known-bad READ bad fd EBADFD")
    try:
        decode_request(b"\x00\x00\x00")
        raise AssertionError("truncated header accepted")
    except TnfsCodecError:
        check(True, "known-bad truncated header rejected")
    check(ERR_EOF == 0x21 and ERR_EBADSESSION == 0xFF,
          "pinned status constants")
    return len(checks)


def _decode_cli(args):
    if args.decode_request is not None:
        try:
            raw = bytes.fromhex(args.decode_request)
            req = decode_request(raw)
            return {
                "schema": SCHEMA_ORACLE,
                "request": {
                    "conn_id": req.conn_id,
                    "seq": req.seq,
                    "cmd": req.cmd,
                    "cmd_name": COMMAND_NAMES.get(req.cmd, "UNKNOWN"),
                    "payload_hex": req.payload.hex(),
                },
            }
        except (ValueError, TnfsCodecError) as exc:
            print("a2-tnfs-oracle: %s" % exc, file=sys.stderr)
            return None
    if args.decode_response is not None:
        try:
            raw = bytes.fromhex(args.decode_response)
            resp = decode_response(raw)
            return {
                "schema": SCHEMA_ORACLE,
                "response": {
                    "conn_id": resp.conn_id,
                    "seq": resp.seq,
                    "cmd": resp.cmd,
                    "cmd_name": COMMAND_NAMES.get(resp.cmd, "UNKNOWN"),
                    "status": resp.status,
                    "status_name": status_name(resp.status),
                    "payload_hex": resp.payload.hex(),
                },
            }
        except (ValueError, TnfsCodecError) as exc:
            print("a2-tnfs-oracle: %s" % exc, file=sys.stderr)
            return None
    return None


def main(argv=None):
    p = argparse.ArgumentParser(prog="a2_tnfs_oracle",
                                description="host TNFS 1.3 UDP oracle/vectors")
    g = p.add_mutually_exclusive_group(required=True)
    g.add_argument("--self-test", action="store_true")
    g.add_argument("--validate-vectors", metavar="FILE")
    g.add_argument("--demo", action="store_true")
    g.add_argument("--decode-request", metavar="HEX")
    g.add_argument("--decode-response", metavar="HEX")
    args = p.parse_args(argv)
    try:
        if args.self_test:
            n = _self_test()
            print("a2-tnfs-oracle: SELF-TEST PASS (%d checks)" % n)
            return 0
        if args.validate_vectors:
            doc = validate_vectors_file(args.validate_vectors)
            good = len(doc["good"])
            bad = len(doc["bad"])
            for vec in doc["good"]:
                replay_vector(vec)
            for vec in doc["bad"]:
                replay_vector(vec)
            print(json.dumps({
                "schema": SCHEMA_ORACLE,
                "vectors_schema": doc["schema"],
                "good_vectors": good,
                "bad_vectors": bad,
                "valid": True,
                "good": good,
                "bad": bad,
            }, sort_keys=True))
            return 0
        if args.demo:
            print(json.dumps(_demo(), sort_keys=True))
            return 0
        out = _decode_cli(args)
        if out is None:
            return 2
        print(json.dumps(out, sort_keys=True))
        return 0
    except (TnfsCodecError, TnfsStatusError, TnfsTransportError,
            AssertionError, OSError, ValueError, KeyError) as exc:
        print("a2-tnfs-oracle: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
