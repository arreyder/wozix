#!/usr/bin/env python3
"""Deterministic loopback NFSv2 mock server for the nfscp host test (A2-1156).

Speaks just enough of Portmapper v2, Mount v1 and NFSv2 over UDP to exercise
the real client: one socket per program, bound to 127.0.0.1 on ephemeral
ports.  The first stdout line is JSON with the three ports.  Everything is
in-memory and seeded, so runs are reproducible.

Modes (malformation is applied to NFS replies only, so mount/portmap still
work unless mode is "all"):
  normal    well-formed replies; WRITE/CREATE update the in-memory tree
  truncate  replies cut to 3 bytes (the client must fail closed)
  drop      no reply at all (the client must time out and exit, not hang)
  garbage   deterministic pseudo-random bytes (bad xid/format)
  stale     the first --stale NFS replies carry a wrong xid (client skips
            them and retransmits, then succeeds)
  fuzz      pseudo-random replies for the first --fuzz NFS requests, then
            normal (a bounded robustness soak; the client may fail, but
            must never crash or hang)
  readdir-noadvance  READDIR replies repeat the request cookie and set
            eof=0, so the client's page loop must fail closed
  readdir-noeof      READDIR replies end after the terminating
            value_follows=0 without the RFC 1094 bool eof word
  readdir-cap        one advancing entry per READDIR reply forever; the
            client's page guard must stop it (A2-1182)

Options:
  --page N  return at most N READDIR entries per reply (0 = all remaining)
  --many N  add a /many directory with N deterministic files

Only the standard library is used, and the tree is fixed, so failures are
reproducible from the printed seed.
"""
import argparse
import json
import random
import socket
import struct
import sys
import threading
import zlib

PROG_PORTMAP = 100000
PROG_MOUNT = 100005
PROG_NFS = 100003
PROC_MNT = 1
PROC_GETATTR = 1
PROC_LOOKUP = 4
PROC_READ = 6
PROC_WRITE = 8
PROC_CREATE = 9
PROC_READDIR = 16
PROC_GETPORT = 3

NFS_OK = 0
NFS_NOENT = 2
NFS_ISDIR = 20
NFS_EXIST = 17
NFS_STALE = 70

HANDLE_PREFIX = b"nfscp:"
FIXED_TIME = 1700000000

INITIAL = {
    "/": ("dir", None),
    "/hello.txt": ("file", b"hello world\n"),
    "/empty.txt": ("file", b""),
    "/sub": ("dir", None),
    "/sub/nested.txt": ("file", b"nested file\n"),
}


def u32(v):
    return struct.pack(">I", v & 0xFFFFFFFF)


def pad4(b):
    return b + b"\x00" * ((4 - len(b) % 4) % 4)


def op(b):
    """Length-prefixed, padded opaque (XDR string/data<>)."""
    return u32(len(b)) + pad4(b)


def handle(path):
    raw = (HANDLE_PREFIX + path.encode("utf-8"))[:32]
    return raw.ljust(32, b"\x00")


def unhandle(h):
    if len(h) != 32 or not h.startswith(HANDLE_PREFIX):
        return None
    return h.rstrip(b"\x00")[len(HANDLE_PREFIX):].decode("utf-8", "replace")


class Cursor:
    def __init__(self, b):
        self.b = b
        self.n = 0

    def u32(self):
        if self.n + 4 > len(self.b):
            raise ValueError("short read")
        v = struct.unpack(">I", self.b[self.n:self.n + 4])[0]
        self.n += 4
        return v

    def opaque(self):
        n = self.u32()
        padded = (n + 3) & ~3
        if self.n + padded > len(self.b):
            raise ValueError("short opaque")
        v = self.b[self.n:self.n + n]
        self.n += padded
        return v

    def skip(self, n):
        self.n += (n + 3) & ~3
        if self.n > len(self.b):
            raise ValueError("short skip")


class Tree:
    def __init__(self):
        self.nodes = {p: [kind, data] for p, (kind, data) in INITIAL.items()}

    def kind(self, path):
        node = self.nodes.get(path)
        return node[0] if node else None

    def data(self, path):
        node = self.nodes.get(path)
        return node[1] if node else None

    def children(self, path):
        base = path.rstrip("/") + "/"
        out = []
        for p in self.nodes:
            if p != "/" and p.startswith(base) and "/" not in p[len(base):]:
                out.append((p, p[len(base):]))
        return sorted(out, key=lambda x: x[1])

    def attrs(self, path):
        kind = self.kind(path)
        if kind is None:
            return None
        isdir = kind == "dir"
        size = 0 if isdir else len(self.data(path))
        fid = zlib.crc32(path.encode()) & 0xFFFF
        words = [
            2 if isdir else 1,                     # type
            0o755 if isdir else 0o644,             # mode
            2 if isdir else 1,                     # nlink
            0, 0,                                  # uid, gid
            size, 4096, 0, (size + 511) // 512,    # size, blocksize, rdev, blocks
            0, fid,                                # fsid, fileid
        ]
        out = b"".join(u32(w) for w in words)
        for _ in range(3):                         # atime, mtime, ctime
            out += u32(FIXED_TIME) + u32(0)
        return out

    def write(self, path, off, data):
        cur = bytearray(self.data(path) or b"")
        if off > len(cur):
            cur += b"\x00" * (off - len(cur))
        end = off + len(data)
        if end > len(cur):
            cur += b"\x00" * (end - len(cur))
        cur[off:end] = data
        self.nodes[path][1] = bytes(cur)

    def create(self, path):
        self.nodes[path] = ["file", b""]


class Mock:
    def __init__(self, args):
        self.args = args
        self.tree = Tree()
        if args.many > 0:
            self.tree.nodes["/many"] = ["dir", None]
            for i in range(args.many):
                self.tree.nodes["/many/f%02d.txt" % i] = ["file", b"page %d\n" % i]
        self.rng = random.Random(args.seed)
        self.fuzz_left = args.fuzz
        self.stale_left = args.stale
        self.pmap = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.mnt = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.nfs = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        for s in (self.pmap, self.mnt, self.nfs):
            s.bind(("127.0.0.1", 0))

    def ports(self):
        return {
            "pmap": self.pmap.getsockname()[1],
            "mount": self.mnt.getsockname()[1],
            "nfs": self.nfs.getsockname()[1],
        }

    # ---- wire ----

    def malform(self, program, reply, xid):
        mode = self.args.mode
        if mode == "normal":
            return reply
        if program != PROG_NFS and mode != "all":
            return reply
        if mode in ("truncate", "all"):
            return reply[:3]
        if mode == "drop":
            return None
        if mode == "garbage":
            n = self.rng.randrange(1, 64)
            return bytes(self.rng.randrange(256) for _ in range(n))
        if mode == "fuzz" and self.fuzz_left > 0:
            self.fuzz_left -= 1
            n = self.rng.randrange(0, 96)
            return bytes(self.rng.randrange(256) for _ in range(n))
        if mode == "stale" and self.stale_left > 0:
            self.stale_left -= 1
            return u32(xid ^ 0x1111) + reply[4:]
        return reply

    @staticmethod
    def parse_call(data):
        c = Cursor(data)
        xid = c.u32()
        mtype = c.u32()
        rpcvers = c.u32()
        prog = c.u32()
        vers = c.u32()
        proc = c.u32()
        c.u32()                                # cred flavor
        c.skip(c.u32())                        # cred body
        c.u32()                                # verf flavor
        c.skip(c.u32())                        # verf body
        if mtype != 0 or rpcvers != 2:
            raise ValueError("not a v2 call")
        return xid, prog, vers, proc, c

    @staticmethod
    def reply(xid, accept, payload):
        return (u32(xid) + u32(1) + u32(0) + u32(0) + u32(0) +
                u32(accept) + payload)

    def serve(self, sock, program, handler):
        while True:
            try:
                data, addr = sock.recvfrom(2048)
            except OSError:
                return
            try:
                xid, prog, vers, proc, c = self.parse_call(data)
                if prog != program:
                    raise ValueError("wrong program")
                payload = handler(vers, proc, c)
                accept = 0
            except (ValueError, struct.error):
                xid = struct.unpack(">I", data[:4])[0] if len(data) >= 4 else 0
                accept = 4                          # GARBAGE_ARGS
                payload = b""
            out = self.reply(xid, accept, payload)
            out = self.malform(program, out, xid)
            if out is None:
                continue
            try:
                sock.sendto(out, addr)
            except OSError:
                return

    # ---- programs ----

    def on_portmap(self, vers, proc, c):
        if vers != 2 or proc != PROC_GETPORT:
            return b""
        prog = c.u32()
        c.u32()                                    # vers
        c.u32()                                    # proto (UDP)
        c.u32()                                    # port (0 = any)
        if prog == PROG_MOUNT:
            return u32(self.ports()["mount"])
        if prog == PROG_NFS:
            return u32(self.ports()["nfs"])
        return u32(0)

    def on_mount(self, vers, proc, c):
        if vers != 1:
            return b""
        if proc == PROC_MNT:
            dirname = c.opaque().decode("utf-8", "replace")
            if not dirname.startswith("/"):
                return u32(2)                       # no such file
            return u32(NFS_OK) + handle("/")
        return b""

    def on_nfs(self, vers, proc, c):
        if vers != 2:
            return b""
        fh = c.b[c.n:c.n + 32]
        c.skip(32)
        path = unhandle(fh)
        if path is None or path not in self.tree.nodes:
            return u32(NFS_STALE)
        attrs = self.tree.attrs(path)

        if proc == PROC_GETATTR:
            return u32(NFS_OK) + attrs
        if proc == PROC_LOOKUP:
            name = c.opaque().decode("utf-8", "replace")
            child = (path.rstrip("/") + "/" + name) if path != "/" else "/" + name
            a = self.tree.attrs(child)
            if a is None:
                return u32(NFS_NOENT)
            return u32(NFS_OK) + handle(child) + a
        if proc == PROC_READ:
            off = c.u32()
            count = c.u32()
            c.u32()                                 # totalcount
            if self.tree.kind(path) != "file":
                return u32(NFS_ISDIR)
            data = self.tree.data(path)[off:off + count]
            return u32(NFS_OK) + attrs + u32(len(data)) + pad4(data)
        if proc == PROC_WRITE:
            off = c.u32()
            count = c.u32()
            if self.tree.kind(path) != "file":
                return u32(NFS_ISDIR)
            if c.n + count > len(c.b):
                raise ValueError("short write data")
            self.tree.write(path, off, c.b[c.n:c.n + count])
            return u32(NFS_OK) + self.tree.attrs(path)
        if proc == PROC_CREATE:
            name = c.opaque().decode("utf-8", "replace")
            child = (path.rstrip("/") + "/" + name) if path != "/" else "/" + name
            if self.tree.kind(path) != "dir":
                return u32(20)                      # not a directory
            if child in self.tree.nodes:
                return u32(NFS_EXIST)
            self.tree.create(child)
            return u32(NFS_OK) + handle(child) + self.tree.attrs(child)
        if proc == PROC_READDIR:
            cookie = c.u32()
            c.u32()                                 # count hint
            if self.tree.kind(path) != "dir":
                return u32(20)                      # not a directory
            if self.args.mode == "readdir-cap":
                # One advancing entry per reply, eof=0 forever: the client's
                # page guard must stop the stream.
                out = u32(1) + u32(0) + op(b"x") + u32(cookie + 1) + u32(0) + u32(0)
                return u32(NFS_OK) + out
            names = self.tree.children(path)
            if self.args.page > 0:
                entries = names[cookie:cookie + self.args.page]
            else:
                entries = names[cookie:]
            out = b""
            for idx, (child, name) in enumerate(entries, start=cookie):
                out += u32(1)                       # dirlist: has entry
                out += u32(zlib.crc32(child.encode()) & 0xFFFF)
                out += op(name.encode())
                if self.args.mode == "readdir-noadvance":
                    out += u32(cookie)              # cookie does not advance
                else:
                    out += u32(idx + 1)             # cookie after this entry
            out += u32(0)                           # end of list
            if self.args.mode != "readdir-noeof":
                done = cookie + len(entries) >= len(names)
                if self.args.mode == "readdir-noadvance":
                    done = False                    # cookie never advances
                out += u32(1 if done else 0)        # RFC 1094 bool eof
            return u32(NFS_OK) + out
        return b""

    def run(self):
        print(json.dumps(self.ports()), flush=True)
        threads = [
            threading.Thread(target=self.serve, args=(self.pmap, PROG_PORTMAP, self.on_portmap), daemon=True),
            threading.Thread(target=self.serve, args=(self.mnt, PROG_MOUNT, self.on_mount), daemon=True),
            threading.Thread(target=self.serve, args=(self.nfs, PROG_NFS, self.on_nfs), daemon=True),
        ]
        for t in threads:
            t.start()
        for t in threads:
            t.join()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", default="normal",
                    choices=["normal", "truncate", "drop", "garbage", "stale", "fuzz", "all",
                             "readdir-noadvance", "readdir-noeof", "readdir-cap"])
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--fuzz", type=int, default=50)
    ap.add_argument("--stale", type=int, default=1)
    ap.add_argument("--page", type=int, default=0,
                    help="max READDIR entries per reply (0 = all)")
    ap.add_argument("--many", type=int, default=0,
                    help="add /many with this many files")
    args = ap.parse_args()
    Mock(args).run()


if __name__ == "__main__":
    main()
