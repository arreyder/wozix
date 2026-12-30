#!/usr/bin/env python3
"""a2_9p -- minimal strict 9P2000 host reference (A2-2166).

Trunk-first facade over the folded A2-2082/A2-2097/A2-2102/A2-2147
implementation in tools/a2-9p2000.py.  It re-exports the 9P2000 codec and
in-memory fake file server without duplicating the wire codec, and adds a
strict tag validation layer and an in-process-only client/server pair:

    * tags are u16 integers (bool rejected);
    * Tversion/Rversion must use NOTAG (0xFFFF);
    * Tflush.oldtag must be 0..0xFFFE (NOTAG invalid);
    * other messages must not use NOTAG, except Rerror (which may reply to
      Tversion with NOTAG);
    * client/server validate lengths, msize, reply tags and fail closed.

Only the in-memory fake server and in-process loopback client are provided;
no socket/TCP helpers or devices are exposed or used.
Design note: docs/architecture/a2-9p.md.
"""
from __future__ import annotations

import importlib.util
import sys
import os

__all__ = [
    "NinePError", "ProtocolError", "Qid", "Stat", "Message",
    "encode_message", "decode_message", "pack_str", "pack_qid",
    "InMemoryServer", "FakeFileServer", "LoopbackClient",
    "MESSAGES", "BY_TYPE", "NOTAG", "NOFID", "QTDIR", "QTFILE",
    "OREAD", "OWRITE", "ORDWR", "OEXEC", "OTRUNC", "ORCLOSE",
    "DMDIR", "DMAPPEND", "DMEXCL", "DMMOUNT", "DMAUTH", "DMSYMLINK",
    "MIN_MSIZE", "MAX_MSG", "MAXWELEM", "MAX_FILE_SIZE",
    "MAX_READ_BYTES", "main",
]

_IMPL_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          "a2-9p2000.py")
_spec = importlib.util.spec_from_file_location("_a2_9p2000_impl", _IMPL_PATH)
if _spec is None or _spec.loader is None:
    raise ImportError(f"cannot load 9P2000 implementation at {_IMPL_PATH}")
_impl = importlib.util.module_from_spec(_spec)
sys.modules[_spec.name] = _impl
_spec.loader.exec_module(_impl)

NinePError = _impl.NinePError
ProtocolError = _impl.ProtocolError
Qid = _impl.Qid
Stat = _impl.Stat
Message = _impl.Message
MESSAGES = _impl.MESSAGES
BY_TYPE = _impl.BY_TYPE
NOTAG = _impl.NOTAG
NOFID = _impl.NOFID
QTDIR = _impl.QTDIR
QTFILE = _impl.QTFILE
OREAD = _impl.OREAD
OWRITE = _impl.OWRITE
ORDWR = _impl.ORDWR
OEXEC = _impl.OEXEC
OTRUNC = _impl.OTRUNC
ORCLOSE = _impl.ORCLOSE
DMDIR = _impl.DMDIR
DMAPPEND = _impl.DMAPPEND
DMEXCL = _impl.DMEXCL
DMMOUNT = _impl.DMMOUNT
DMAUTH = _impl.DMAUTH
DMSYMLINK = _impl.DMSYMLINK
MIN_MSIZE = _impl.MIN_MSIZE
MAX_MSG = _impl.MAX_MSG
MAXWELEM = _impl.MAXWELEM
MAX_FILE_SIZE = _impl.MAX_FILE_SIZE
MAX_READ_BYTES = _impl.MAX_READ_BYTES
pack_str = _impl.pack_str
pack_qid = _impl.pack_qid
pack_stat = _impl.pack_stat


def _check_tag(tag, type_name, label="tag"):
    if isinstance(tag, bool) or not isinstance(tag, int) \
            or not 0 <= tag <= 0xFFFF:
        raise ProtocolError(
            f"{type_name}: {label} must be a u16 integer, got {tag!r}")
    if type_name in ("Tversion", "Rversion"):
        if tag != NOTAG:
            raise ProtocolError(
                f"{type_name} requires NOTAG (0xFFFF), got 0x{tag:04X}")
    elif type_name == "Rerror":
        pass  # may carry NOTAG when replying to Tversion
    elif tag == NOTAG:
        raise ProtocolError(f"{type_name} must not use NOTAG (0xFFFF)")


def _check_oldtag(oldtag):
    if isinstance(oldtag, bool) or not isinstance(oldtag, int) \
            or not 0 <= oldtag <= 0xFFFE:
        raise ProtocolError(
            f"Tflush oldtag must be 0..0xFFFE, got {oldtag!r}")


def encode_message(type_name, tag, **kw):
    """Strictly encode one 9P2000 message (validates tag rules)."""
    if not isinstance(type_name, str) or type_name not in MESSAGES:
        raise ProtocolError(f"unknown message type {type_name}")
    _check_tag(tag, type_name)
    if type_name == "Tflush":
        _check_oldtag(kw.get("oldtag"))
    return _impl.encode_message(type_name, tag, **kw)


def decode_message(raw):
    """Strictly decode one 9P2000 message (length + tag rules)."""
    msg = _impl.decode_message(raw)
    _check_tag(msg.tag, msg.type_name)
    if msg.type_name == "Tflush":
        _check_oldtag(msg.fields.get("oldtag"))
    return msg


class InMemoryServer(_impl.InMemoryServer):
    """Fake in-memory 9P2000 file server with strict frame/tag entry.

    Frames with bad lengths or illegal tags are dropped (None), matching
    the untaggable-frame policy; valid frames dispatch in memory only.
    """

    def handle(self, raw):
        try:
            decode_message(raw)
        except ProtocolError:
            return None
        reply = super().handle(raw)
        if reply is not None:
            try:
                decode_message(reply)
            except ProtocolError:
                return None
        return reply


FakeFileServer = InMemoryServer


class LoopbackClient(_impl.LoopbackClient):
    """In-process loopback client using strict encoding/tag echo checks."""

    def _call_with_tag(self, type_name, tag, **kw):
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
        msg = decode_message(reply_raw)
        if msg.tag != tag:
            raise ProtocolError(
                f"tag mismatch: sent 0x{tag:04X} got 0x{msg.tag:04X}")
        if msg.type_name == "Rerror":
            raise NinePError(msg.fields["ename"])
        expected = _impl._expected_reply(type_name)
        if msg.type_name != expected:
            raise ProtocolError(
                f"unexpected reply {msg.type_name} for {type_name}, "
                f"expected {expected}")
        return msg

    def _call(self, type_name, **kw):
        tag = self._tag
        self._tag = (self._tag + 1) % 0xFFFE + 1
        return self._call_with_tag(type_name, tag, **kw)

    def version(self):
        offered = self.msize
        msg = self._call_with_tag(
            "Tversion", NOTAG, msize=offered, version="9P2000")
        if msg.type_name != "Rversion":
            raise ProtocolError(f"expected Rversion, got {msg.type_name}")
        version = msg.fields["version"]
        got = msg.fields["msize"]
        if version != "9P2000":
            raise NinePError(f"version rejected: {version}")
        if not MIN_MSIZE <= got <= min(offered, MAX_MSG):
            raise ProtocolError(
                f"server returned invalid msize {got} (offered {offered})")
        self.msize = got
        return got, version


def main(argv=None) -> int:
    """Bounded demo CLI over the strict in-memory server (no sockets).

    Mirrors tools/a2-9p2000.py's CLI contract: success JSON (or plain
    text) on stdout with exit 0; with --json, failures print one JSON
    object ({"error", "error_type"}) to stderr and exit 1; usage
    errors exit 2. Paths are confined to the server root ('..' or a
    missing element is an error, never an escape).
    """
    import json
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
        return fail(f"unknown argument(s): {' '.join(rest)}", "usage", 2)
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
        c.clunk(1)
        c.clunk(0)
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
    sys.exit(main())
