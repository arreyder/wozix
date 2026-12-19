#!/usr/bin/env python3
"""Deterministic FAT16/FAT32 fixture checks for fatcp (A2-1153).

Each image is formatted by mkfs.vfat (a real boot sector, FATs and FSInfo),
populated by a small FAT writer below, then validated by fsck.fat. fatcp
must list and copy every file byte-exact, follow a partition at a nonzero
LBA, trim the last cluster to the file size, survive a FAT loop, and refuse
FAT12, an MBR with no FAT partition, and a truncated image.

usage: test.py <fatcp>   (the host-compiled binary)
"""
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

exe = Path(sys.argv[1]).resolve()


def run(*a, ok=True):
    r = subprocess.run([exe, *map(str, a)], capture_output=True)
    assert (r.returncode == 0) == ok, (a, r.returncode, r.stdout[:200], r.stderr[:400])
    return r.stdout


def pattern(seed, n):
    return bytes(((i * seed + seed * 5 + 1) & 0xFF) for i in range(n))


def mkfs(path, mb, fat, spc, label="TESTVOL"):
    path.write_bytes(bytes(mb * 1024 * 1024))
    subprocess.run(["mkfs.vfat", "-F", str(fat), "-s", str(spc), "-S", "512",
                    "-n", label, str(path)], check=True, capture_output=True)


def wrap_mbr(src, dst, ptype, lba=2048):
    fs = src.read_bytes()
    out = bytearray(lba * 512 + len(fs))
    out[510:512] = b"\x55\xAA"
    p = 0x1BE
    out[p] = 0x80
    out[p + 4] = ptype
    struct.pack_into("<I", out, p + 8, lba)
    struct.pack_into("<I", out, p + 12, len(fs) // 512)
    out[lba * 512:] = fs
    dst.write_bytes(out)


class Fat:
    """A minimal FAT writer: allocate chains, write files and directories."""

    def __init__(self, path):
        self.path = path
        self.img = bytearray(path.read_bytes())
        self.base = 0
        if not self.bpb(0) and self.img[510:512] == b"\x55\xAA":
            for i in range(4):
                p = 0x1BE + 16 * i
                if self.img[p + 4] in (1, 4, 6, 0x0B, 0x0C, 0x0E):
                    self.base = struct.unpack_from("<I", self.img, p + 8)[0] * 512
        assert self.bpb(self.base), "mkfs output has no BPB"
        b = self.base
        self.spc = self.img[b + 13]
        self.reserved = self.u16(b + 14)
        self.nfats = self.img[b + 16]
        self.root_ents = self.u16(b + 17)
        self.total = self.u16(b + 19) or self.u32(b + 32)
        self.fatsz = self.u16(b + 22) or self.u32(b + 36)
        self.fsinfo = self.u16(b + 48)
        self.root_cluster = self.u32(b + 44)
        self.is32 = self.root_ents == 0 and self.u16(b + 22) == 0 and self.fatsz
        self.root_secs = (self.root_ents * 32 + 511) // 512
        self.fat_lba = b // 512 + self.reserved
        self.root_lba = self.fat_lba + self.nfats * self.fatsz
        self.data_lba = self.root_lba + self.root_secs
        self.clusters = (self.total - (self.reserved + self.nfats * self.fatsz +
                                       self.root_secs)) // self.spc
        self.bytes_cluster = self.spc * 512

    def bpb(self, off):
        return (off + 512 <= len(self.img) and self.img[off + 11] == 0x00 and
                self.u16(off + 11) in (512, 1024, 2048, 4096) and
                self.img[off + 13] and self.u16(off + 14))
    def u16(self, o):
        return struct.unpack_from("<H", self.img, o)[0]
    def u32(self, o):
        return struct.unpack_from("<I", self.img, o)[0]

    def fat_get(self, c):
        off = (self.fat_lba * 512 + (c * 4 if self.is32 else c * 2))
        return self.u32(off) & 0x0FFFFFFF if self.is32 else self.u16(off)

    def fat_set(self, c, v):
        for i in range(self.nfats):
            off = (self.fat_lba + i * self.fatsz) * 512 + (c * 4 if self.is32 else c * 2)
            if self.is32:
                struct.pack_into("<I", self.img, off, v & 0x0FFFFFFF)
            else:
                struct.pack_into("<H", self.img, off, v)

    def alloc(self, n):
        chain, c = [], 2
        while len(chain) < n:
            assert c < self.clusters + 2, "image full"
            if self.fat_get(c) == 0:
                chain.append(c)
            c += 1
        for i, c in enumerate(chain):
            eoc = 0x0FFFFFFF if self.is32 else 0xFFFF
            self.fat_set(c, eoc if i == len(chain) - 1 else chain[i + 1])
        return chain

    def slots(self, where):
        if where == "root" and not self.is32:
            for s in range(self.root_secs):
                for i in range(16):
                    yield (self.root_lba + s) * 512 + i * 32
            return
        c, hops = (self.root_cluster if where == "root" else where), 0
        while 2 <= c < self.clusters + 2:
            hops += 1
            assert hops < self.clusters + 2, "dir loop"
            base = (self.data_lba + (c - 2) * self.spc) * 512
            for s in range(self.spc):
                for i in range(16):
                    yield base + s * 512 + i * 32
            nxt = self.fat_get(c)
            c = 0 if nxt >= (0x0FFFFFF7 if self.is32 else 0xFFF7) or nxt < 2 else nxt

    def dir_add(self, where, e):
        for off in self.slots(where):
            if self.img[off] in (0x00, 0xE5):
                self.img[off:off + 32] = e
                return
        raise AssertionError("directory full")

    def ent(self, name, attr=0x20, cluster=0, size=0, lower=False):
        e = bytearray(32)
        if name in (".", ".."):
            e[0:8] = name.ljust(8)[:8].encode()
            e[8:11] = b"   "
        else:
            base, _, ext = name.partition(".")
            e[0:8] = base.upper().ljust(8)[:8].encode()
            e[8:11] = ext.upper().ljust(3)[:3].encode()
        e[11] = attr
        e[12] = 0x18 if lower else 0
        struct.pack_into("<H", e, 26, cluster & 0xFFFF)
        if self.is32:
            struct.pack_into("<H", e, 20, (cluster >> 16) & 0xFFFF)
        struct.pack_into("<I", e, 28, size)
        return e

    def mkfile(self, where, name, data, lower=False):
        chain = self.alloc(max(1, (len(data) + self.bytes_cluster - 1) // self.bytes_cluster)) if data else []
        for i, c in enumerate(chain):
            off = (self.data_lba + (c - 2) * self.spc) * 512
            self.img[off:off + len(data[i * self.bytes_cluster:])] = data[i * self.bytes_cluster:]
        self.dir_add(where, self.ent(name, 0x20, chain[0] if chain else 0, len(data), lower))

    def mkdir(self, where, name):
        c = self.alloc(1)[0]
        base = (self.data_lba + (c - 2) * self.spc) * 512
        dot = self.ent(".", 0x10, c)
        parent = 0 if where == "root" else where    # FAT32 root: .. is cluster 0
        dd = self.ent("..", 0x10, parent)
        self.img[base:base + 32] = dot
        self.img[base + 32:base + 64] = dd
        self.dir_add(where, self.ent(name, 0x10, c))
        return c

    def flush(self):
        if self.is32 and self.fsinfo:
            free = sum(1 for c in range(2, self.clusters + 2) if self.fat_get(c) == 0)
            off = (self.base // 512 + self.fsinfo) * 512    # partition-relative
            struct.pack_into("<I", self.img, off + 488, free)
            struct.pack_into("<I", self.img, off + 492, 0xFFFFFFFF)
        self.path.write_bytes(self.img)


def populate(img):
    f = Fat(img)
    files = {}
    f.mkfile("root", "HELLO.TXT", b"hello fat\n")
    files["HELLO.TXT"] = b"hello fat\n"
    files["BIG.BIN"] = pattern(3, 3000)
    f.mkfile("root", "BIG.BIN", files["BIG.BIN"])
    files["EDGE.TXT"] = pattern(7, 513)
    f.mkfile("root", "EDGE.TXT", files["EDGE.TXT"])
    f.mkfile("root", "EMPTY", b"")
    files["EMPTY"] = b""
    files["lower.txt"] = b"lower\n"
    f.mkfile("root", "LOWER.TXT", files["lower.txt"], lower=True)
    f.dir_add("root", bytes([0xE5]) + b"DELETED BIN" + bytes(20))   # deleted slot
    sub = f.mkdir("root", "SUB")
    files["SUB/NOTES.TXT"] = pattern(5, 100)
    f.mkfile(sub, "NOTES.TXT", files["SUB/NOTES.TXT"])
    deep = f.mkdir(sub, "DEEP")
    files["SUB/DEEP/X.BIN"] = bytes(range(5, 10))
    f.mkfile(deep, "X.BIN", files["SUB/DEEP/X.BIN"])
    f.flush()
    order = [("HELLO.TXT", "-", 10), ("BIG.BIN", "-", 3000), ("EDGE.TXT", "-", 513),
             ("EMPTY", "-", 0), ("lower.txt", "-", 6), ("SUB", "d", 0)]
    return files, order


def listing(order):
    return "\\\n" + "".join("%c %8lu %s\n" % (d, n, name) for name, d, n in order)


def fsck_clean(img, offset=0):
    probe = img
    if offset:
        probe = img.with_suffix(".fs")
        probe.write_bytes(img.read_bytes()[offset * 512:])
    r = subprocess.run(["fsck.fat", "-n", str(probe)], capture_output=True)
    assert r.returncode == 0, (r.stdout[-400:], r.stderr[-200:])


def check_image(img, offset=0):
    files, order = populate(img)
    fsck_clean(img, offset)
    assert run("ls", img) == listing(order).encode(), run("ls", img)
    assert run("ls", img, "SUB") == b"\\SUB\n-      100 NOTES.TXT\nd        0 DEEP\n"
    assert run("ls", img, "SUB/DEEP") == b"\\SUB/DEEP\n-        5 X.BIN\n"
    for name, data in files.items():
        assert run("cat", img, name) == data, name
    for name, data in files.items():
        dst = img.parent / "out"
        dst.write_bytes(b"x")
        run("get", img, name, dst, ok=False)
        assert dst.read_bytes() == b"x"
        dst.unlink()
        run("get", img, name, dst)
        assert dst.read_bytes() == data, name
        dst.unlink()
    run("cat", img, "SUB", ok=False)
    run("get", img, "SUB", img.parent / "out", ok=False)
    run("get", img, "NOPE", img.parent / "out", ok=False)
    assert not (img.parent / "out").exists()
    return files


with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    i16 = d / "fat16.img"
    mkfs(i16, 16, 16, 1)
    check_image(i16)
    print("fatcp: FAT16 superfloppy PASS (multi-cluster, empty, NT lower-case)")

    i16m = d / "fat16mbr.img"
    mkfs(i16m, 32, 16, 8)
    wrap_mbr(i16m, d / "fat16mbr.wrapped", 0x06)
    shutil.move(d / "fat16mbr.wrapped", i16m)
    check_image(i16m, offset=2048)
    print("fatcp: FAT16 MBR at LBA 2048, 4 KiB clusters PASS")

    i32 = d / "fat32.img"
    mkfs(i32, 64, 32, 1)
    check_image(i32)
    print("fatcp: FAT32 superfloppy PASS")

    i32m = d / "fat32mbr.img"
    mkfs(i32m, 66, 32, 2)
    wrap_mbr(i32m, d / "fat32mbr.wrapped", 0x0C)
    shutil.move(d / "fat32mbr.wrapped", i32m)
    check_image(i32m, offset=2048)
    print("fatcp: FAT32 MBR at LBA 2048 PASS")

    # failure paths
    i12 = d / "fat12.img"
    mkfs(i12, 1, 12, 1)
    r = subprocess.run([exe, "ls", str(i12)], capture_output=True)
    assert r.returncode != 0 and b"not a FAT16/FAT32" in r.stderr, r.stderr

    nofat = d / "nofat.img"
    nofat.write_bytes(i16m.read_bytes())
    x = bytearray(nofat.read_bytes())
    x[0x1BE + 4] = 0x83                                    # no FAT partition
    nofat.write_bytes(x)
    r = subprocess.run([exe, "ls", str(nofat)], capture_output=True)
    assert r.returncode != 0, r.stdout

    trunc = d / "trunc.img"
    trunc.write_bytes(i16.read_bytes()[:64 * 1024])
    r = subprocess.run([exe, "cat", str(trunc), "BIG.BIN"], capture_output=True)
    assert r.returncode != 0

    loop = d / "loop.img"
    f = Fat(i16)
    c = None
    for off in f.slots("root"):                             # BIG.BIN's first cluster
        if f.img[off] and f.img[off] != 0xE5 and f.img[off:off + 11] == b"BIG     BIN":
            c = struct.unpack_from("<H", f.img, off + 26)[0]
            break
    assert c, "BIG.BIN not in the root entry"
    chain = [c]
    while True:
        n = f.fat_get(chain[-1])
        if n >= 0xFFF7:
            break
        chain.append(n)
    f.fat_set(chain[-1], chain[0])                          # point the tail back
    loop.write_bytes(f.img)
    r = subprocess.run([exe, "cat", str(loop), "BIG.BIN"], capture_output=True, timeout=30)
    assert r.returncode != 0, "FAT loop must fail, not hang"
    print("fatcp: PASS (ls/cat/get round-trip, MBR, clusters, FAT12/no-FAT/loop/trunc)")
