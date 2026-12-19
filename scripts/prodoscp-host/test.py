#!/usr/bin/env python3
"""Deterministic ProDOS volume fixture checks for prodoscp (A2-1153).

Builds a 280-block ProDOS volume in memory: a two-block volume directory,
seedling/sapling/tree files, a sparse sapling, a nested subdirectory, a
deleted slot, 15-character and high-bit names. Then:

  - cross-checks the whole tree against the in-repo Go reader
    (internal/prodos via cmd/a2disk ls -json) so the fixture is real;
  - byte-compares ls/cat/get against the written data;
  - exercises the failure paths (not a volume, not found, directory,
    O_EXCL, truncated image, directory-chain loop).

usage: test.py <prodoscp>   (the host-compiled binary)
"""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

exe = Path(sys.argv[1]).resolve()
ROOT = Path(__file__).resolve().parent.parent.parent

BLK = 512
DIRB = 0x27
VOLNAME = "TESTVOL"


def run(*a, ok=True):
    r = subprocess.run([exe, *map(str, a)], capture_output=True)
    assert (r.returncode == 0) == ok, (a, r.returncode, r.stdout[:200], r.stderr[:400])
    return r.stdout


def be16(v):
    return bytes((v & 0xFF, (v >> 8) & 0xFF))


def be24(v):
    return bytes((v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF))


def entry(name, st, ftype, key=0, used=0, eof=0, aux=0):
    e = bytearray(DIRB)
    hi = bytes((ord(c) | 0x80) for c in name)      # ProDOS names carry the high bit
    e[0] = (st << 4) | len(hi)
    e[1:1 + len(hi)] = hi
    e[0x10] = ftype
    e[0x11:0x13] = be16(key)
    e[0x13:0x15] = be16(used)
    e[0x15:0x18] = be24(eof)
    e[0x1F:0x21] = be16(aux)
    return e


def header(kind, name, parent=0, pentry=0, count=0):
    e = bytearray(DIRB)
    hi = bytes((ord(c) | 0x80) for c in name)
    e[0] = (kind << 4) | len(hi)
    e[1:1 + len(hi)] = hi
    e[0x1E] = 0xE3
    e[0x1F] = DIRB
    e[0x20] = 0x0D
    e[0x21:0x23] = be16(count)
    e[0x23:0x25] = be16(parent)
    e[0x25] = pentry
    e[0x26] = DIRB
    return e


class Vol:
    def __init__(self, blocks=280):
        self.img = bytearray(blocks * BLK)
        self.n = blocks
        self.used = {0, 1, 2, 3, 4, 5, 6}
        self.dir = []                              # (name, kind, blocks, eof) listing order

    def take(self, data=None, count=1):
        b = 7
        while any((b + i) in self.used for i in range(count)):
            b += 1
        self.used.update(range(b, b + count))
        if data is not None:
            self.img[b * BLK:b * BLK + len(data)] = data
        return b

    def wblk(self, b, data, off=0):
        self.img[b * BLK + off:b * BLK + off + len(data)] = data

    def pointers(self, ptrs):
        b = bytearray(BLK)
        for i, p in enumerate(ptrs):
            b[i] = p & 0xFF
            b[256 + i] = p >> 8
        return b

    def write_dir(self, blocks, hdr, entries):
        """Write a directory: entries fill the slots after the header in order."""
        items = [hdr] + list(entries)
        data = {b: bytearray(BLK) for b in blocks}
        for i, b in enumerate(blocks):
            data[b][0:2] = be16(blocks[i - 1] if i else 0)
            data[b][2:4] = be16(blocks[i + 1] if i + 1 < len(blocks) else 0)
        slot = 0
        for b in blocks:
            for i in range(13):
                if slot < len(items):
                    data[b][4 + i * DIRB:4 + (i + 1) * DIRB] = items[slot]
                slot += 1
        for b in blocks:
            self.wblk(b, data[b])

    def seal(self):
        bm = bytearray(BLK)
        for b in range(self.n):
            if b not in self.used:
                bm[b >> 3] |= 1 << (b & 7)
        self.wblk(6, bm)


def pattern(seed, n):
    return bytes(((i * seed + seed * 3 + 1) & 0xFF) for i in range(n))


def build(path):
    v = Vol()
    hello = pattern(7, 300)
    big = pattern(3, 700)
    tree = pattern(5, 1500)
    sparse_data = pattern(11, 512)
    edge, high, long_, notes, xbin, cont = b"!", bytes(range(1, 6)), b"long-name\n", b"hello notes\n", bytes(range(5, 10)), b"continue\n"
    fills = [b"f1", b"f2", b"f3", b"f4"]

    hb = v.take(hello)
    bi = v.take()
    bd = [v.take(big[0:512]), v.take(big[512:700])]
    v.wblk(bi, v.pointers(bd))
    tm = v.take()
    ti = v.take()
    td = [v.take(tree[0:512]), v.take(tree[512:1024]), v.take(tree[1024:1500])]
    v.wblk(ti, v.pointers([td[0], td[1], td[2]]))
    v.wblk(tm, v.pointers([ti, 0]))
    si = v.take()
    sd = v.take(sparse_data)
    v.wblk(si, v.pointers([sd, 0]))
    ed = v.take(edge)
    hd = v.take(high)
    ld = v.take(long_)
    sub = v.take()
    nd = v.take(notes)
    deep = v.take()
    xd = v.take(xbin)
    cd = v.take(cont)
    fd = [v.take(f) for f in fills]

    # the volume directory: 12 slots in block 2, SUB and CONT carry into block 3
    ents = [
        entry("HELLO", 1, 0x04, hb, 1, len(hello)),
        entry("BIG.DAT", 2, 0x06, bi, 3, len(big)),
        entry("TREE.BIN", 3, 0x06, tm, 5, len(tree)),
        entry("SPARSE.BIN", 2, 0x06, si, 2, 1024),
        entry("EDGE.TXT", 1, 0x04, ed, 1, len(edge)),
        entry("HIGH", 1, 0x06, hd, 1, len(high)),
        entry("A12345678901234", 1, 0x04, ld, 1, len(long_)),
        entry("F1", 1, 0x04, fd[0], 1, len(fills[0])),
        entry("F2", 1, 0x04, fd[1], 1, len(fills[1])),
        entry("F3", 1, 0x04, fd[2], 1, len(fills[2])),
        entry("F4", 1, 0x04, fd[3], 1, len(fills[3])),
        entry("GONE", 0, 0xFF, 0, 0, 0),           # a deleted slot, skipped
        entry("SUB", 0xD, 0x0F, sub, 1, 512),
        entry("CONT", 1, 0x04, cd, 1, len(cont)),
    ]
    v.write_dir([2, 3], header(0xF, VOLNAME, count=14), ents)
    v.write_dir([sub], header(0xE, "SUB", parent=2, pentry=12, count=2), [
        entry("NOTES.TXT", 1, 0x04, nd, 1, len(notes)),
        entry("DEEP", 0xD, 0x0F, deep, 1, 512),
    ])
    v.write_dir([deep], header(0xE, "DEEP", parent=sub, pentry=1, count=1), [
        entry("X.BIN", 1, 0x06, xd, 1, len(xbin)),
    ])
    v.seal()

    files = {
        "HELLO": ("TXT", 1, len(hello), hello),
        "BIG.DAT": ("BIN", 3, len(big), big),
        "TREE.BIN": ("BIN", 5, len(tree), tree),
        "SPARSE.BIN": ("BIN", 2, 1024, sparse_data + bytes(512)),
        "EDGE.TXT": ("TXT", 1, len(edge), edge),
        "HIGH": ("BIN", 1, len(high), high),
        "A12345678901234": ("TXT", 1, len(long_), long_),
        "F1": ("TXT", 1, len(fills[0]), fills[0]),
        "F2": ("TXT", 1, len(fills[1]), fills[1]),
        "F3": ("TXT", 1, len(fills[2]), fills[2]),
        "F4": ("TXT", 1, len(fills[3]), fills[3]),
        "SUB": ("DIR", 1, 512, b""),
        "CONT": ("TXT", 1, len(cont), cont),
        "SUB/NOTES.TXT": ("TXT", 1, len(notes), notes),
        "SUB/DEEP": ("DIR", 1, 512, b""),
        "SUB/DEEP/X.BIN": ("BIN", 1, len(xbin), xbin),
    }
    order = ["HELLO", "BIG.DAT", "TREE.BIN", "SPARSE.BIN", "EDGE.TXT", "HIGH",
             "A12345678901234", "F1", "F2", "F3", "F4", "SUB", "CONT"]
    path.write_bytes(v.img)
    return files, order


def lines(files, names):
    out = []
    for n in names:
        kind, blocks, eof, _ = files[n]
        out.append("%-3s %5u %8lu %s\n" % (kind, blocks, (eof,)))
    return "".join(out)


def oracle(img):
    """The in-repo ProDOS reader (build/tools/a2disk, else go run) as text.

    JSON output replaces the P8 high-bit name bytes, so parse the listing:
    a /DIR/ line switches the prefix, entries carry "TYPE n blk m bytes"."""
    tool = ROOT / "build/tools/a2disk"
    cmd = [str(tool)] if tool.exists() else ["go", "run", "./cmd/a2disk"]
    env = dict(os.environ, GOFLAGS=os.environ.get("GOFLAGS", "-buildvcs=false"))
    r = subprocess.run(cmd + ["ls", str(img)], cwd=ROOT, capture_output=True, env=env)
    assert r.returncode == 0, ("a2disk oracle", r.stderr[-300:])

    def plain(text):        # mask the ProDOS high bit
        return bytes(ord(c) & 0x7F for c in text).decode("ascii")

    out = {}
    for line in r.stdout.decode("latin-1").splitlines():
        if line.startswith("/"):
            continue                       # the one volume header line
        m = re.match(r"\s+(\S+)\s+(\S+)\s+(\d+) blk\s+(\d+) bytes", line)
        assert m, line
        out[plain(m.group(1))] = {
            "dir": m.group(2) == "DIR", "blocks_used": int(m.group(3)),
            "eof": int(m.group(4))}
    return out


with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    img = d / "test.po"
    files, order = build(img)

    # 1. the fixture must be a real ProDOS volume for the Go reader
    got = oracle(img)
    assert set(got) == set(files), (sorted(got), sorted(files))
    for name, (kind, blocks, eof, _) in files.items():
        e = got[name]
        assert e["dir"] == (kind == "DIR"), (name, e)
        assert e["eof"] == eof and e["blocks_used"] == blocks, (name, e)
    print("prodoscp: fixture validated against internal/prodos (%d entries)" % len(files))

    # 2. ls: exact text, high-bit names masked, chained directory block
    want = "/%s/\n" % VOLNAME + "".join(
        "%-3s %5u %8lu %s\n" % (files[n][0], files[n][1], files[n][2], n) for n in order)
    out = run("ls", img)
    assert out == want.encode(), (out[:400], want[:400])
    assert max(out) < 0x80, "ls output carries high-bit bytes"
    sub = run("ls", img, "SUB")
    want_sub = ("/%s/SUB\n" % VOLNAME +
                "%-3s %5u %8lu %s\n" % ("TXT", 1, 12, "NOTES.TXT") +
                "%-3s %5u %8lu %s\n" % ("DIR", 1, 512, "DEEP"))
    assert sub == want_sub.encode(), sub
    assert run("ls", img, "/SUB/DEEP") == ("/%s/SUB/DEEP\n" % VOLNAME +
                                           "%-3s %5u %8lu X.BIN\n" % ("BIN", 1, 5)).encode()

    # 3. cat: byte-exact for every file, including the sparse sapling
    for name, (kind, blocks, eof, data) in files.items():
        if kind == "DIR":
            continue
        assert run("cat", img, name) == data, name
    buf = subprocess.run([exe, "cat", str(img), "HIGH"], capture_output=True)
    assert buf.stdout == b"\x01\x02\x03\x04\x05" and buf.returncode == 0

    # 4. get: byte-exact, O_EXCL, directory and missing refusals
    for name, (kind, blocks, eof, data) in files.items():
        if kind == "DIR":
            continue
        dst = d / "out"
        dst.write_bytes(b"x")
        run("get", img, name, dst, ok=False)       # refuses an existing output
        assert dst.read_bytes() == b"x"
        dst.unlink()
        run("get", img, name, dst)
        assert dst.read_bytes() == data, name
        dst.unlink()
    run("get", img, "SUB", d / "out", ok=False)
    assert not (d / "out").exists()
    run("get", img, "NOPE", d / "out", ok=False)
    assert not (d / "out").exists()
    run("cat", img, "SUB", ok=False)

    # 5. failure paths: not a volume, truncated, directory-chain loop
    bad = d / "bad.po"
    bad.write_bytes(bytes(img.read_bytes()))
    image = bytearray(bad.read_bytes())
    image[2 * BLK + 4] = 0x10                        # seedling where the header was
    bad.write_bytes(image)
    r = subprocess.run([exe, "ls", str(bad)], capture_output=True)
    assert r.returncode != 0 and b"not a ProDOS volume" in r.stderr, r.stderr
    trunc = d / "trunc.po"
    trunc.write_bytes(img.read_bytes()[:8 * BLK + 100])
    run("cat", trunc, "BIG.DAT", ok=False)
    loop = d / "loop.po"
    image = bytearray(img.read_bytes())
    image[3 * BLK + 2:3 * BLK + 4] = be16(2)         # block 3 points back at block 2
    loop.write_bytes(image)
    run("ls", loop, ok=False)
    print("prodoscp: PASS (ls/cat/get round-trip, sparse, nesting, high-bit, "
          "corruption)")
