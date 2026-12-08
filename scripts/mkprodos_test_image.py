#!/usr/bin/env python3
"""Build a deterministic ProDOS 8 .po image for the A2-548 pdcp reader tests.

Creates a genuine ProDOS block image (0x27-byte entries, 13 entries/block,
linked directory blocks, seedling/sapling/tree files, a sparse block, nested
subdirectories). The image is independently validated in the test runner by
`acx list -r` / `acx export` and the Go internal/prodos walker.

Usage: mkprodos_test_image.py <out.po> [--size-blocks N]
"""
import argparse
import os
import struct
import sys

BLOCK = 512
ENTRY_LEN = 0x27
EPB = 0x0D          # entries per block
STOR_DEL, STOR_SEED, STOR_SAP, STOR_TREE, STOR_SUB, STOR_SUBHDR, STOR_VOLHDR = \
    0x0, 0x1, 0x2, 0x3, 0xD, 0xE, 0xF

FT_BIN, FT_TXT, FT_DIR, FT_SYS = 0x06, 0x04, 0x0F, 0xFF


class Alloc:
    def __init__(self, total, start):
        self.total = total
        self.next = start
        self.used = set(range(0, start))

    def blocks(self, n=1):
        out = list(range(self.next, self.next + n))
        if not out or out[-1] >= self.total:
            raise SystemExit("mkprodos: image too small")
        self.used.update(out)
        self.next += n
        return out


def _nb(name):
    return name.encode("ascii") if isinstance(name, str) else bytes(name)


def dirent(st, name, ftype, key, blocks_used, eof, aux=0, header_ptr=0):
    name = _nb(name)
    e = bytearray(ENTRY_LEN)
    e[0] = (st << 4) | len(name)
    e[1:1 + len(name)] = name
    e[16] = ftype
    struct.pack_into("<H", e, 17, key)
    struct.pack_into("<H", e, 19, blocks_used)
    e[21] = eof & 0xFF
    e[22] = (eof >> 8) & 0xFF
    e[23] = (eof >> 16) & 0xFF
    struct.pack_into("<H", e, 31, aux)
    struct.pack_into("<H", e, 37, header_ptr)
    return e


def dir_header(st, name, child_or_bitmap, total_blocks):
    name = _nb(name)
    e = bytearray(ENTRY_LEN)
    e[0] = (st << 4) | len(name)
    e[1:1 + len(name)] = name
    e[31] = ENTRY_LEN
    e[32] = EPB
    struct.pack_into("<H", e, 33, 0)                 # file_count (filled later)
    struct.pack_into("<H", e, 35, child_or_bitmap)   # bitmap ptr / parent ptr
    struct.pack_into("<H", e, 37, total_blocks)
    return e


def put_index(ib, entries):
    """ProDOS index block: low bytes in [0..255], high bytes in [256..511]."""
    for i, bn in enumerate(entries):
        ib[i] = bn & 0xFF
        ib[256 + i] = (bn >> 8) & 0xFF


def write_entries(blocks, entries, key_index):
    """Place header (already at blocks[key_index][4]) plus entries in order."""
    bi = key_index
    slot = 1  # slot 0 of the key block is the header
    for ent in entries:
        if slot >= EPB:
            bi += 1
            slot = 0
        off = 4 + slot * ENTRY_LEN
        blocks[bi][off:off + ENTRY_LEN] = ent
        slot += 1


def write_file(img, alloc, data, force_tree=False, sparse=()):
    eof = len(data)
    if eof == 0:
        return 0, 0, 0
    nblocks = (eof + BLOCK - 1) // BLOCK
    db, used = [], 0
    for i in range(nblocks):
        if i in sparse:
            db.append(0)
            continue
        b = alloc.blocks(1)[0]
        db.append(b)
        used += 1
        chunk = data[i * BLOCK:(i + 1) * BLOCK]
        img[b * BLOCK:b * BLOCK + len(chunk)] = chunk
    if nblocks == 1:
        return db[0], 1, eof
    if nblocks <= 256 and not force_tree:
        idx = alloc.blocks(1)[0]
        used += 1
        ib = bytearray(BLOCK)
        put_index(ib, db)
        img[idx * BLOCK:idx * BLOCK + BLOCK] = ib
        return idx, used, eof
    nsapl = (nblocks + 255) // 256
    sapls = []
    for s in range(nsapl):
        sidx = alloc.blocks(1)[0]
        used += 1
        ib = bytearray(BLOCK)
        put_index(ib, db[s * 256:(s + 1) * 256])
        img[sidx * BLOCK:sidx * BLOCK + BLOCK] = ib
        sapls.append(sidx)
    master = alloc.blocks(1)[0]
    used += 1
    mb = bytearray(BLOCK)
    put_index(mb, sapls)
    img[master * BLOCK:master * BLOCK + BLOCK] = mb
    return master, used, eof


def sparsify(data, sparse):
    d = bytearray(data)
    for i in sparse:
        for j in range(i * 512, min((i + 1) * 512, len(d))):
            d[j] = 0
    return bytes(d)


def dir_block_count(nentries):
    if nentries <= 12:
        return 1
    return 1 + (nentries - 12 + 12) // 13


class Dir:
    def __init__(self, name, parent):
        self.name = name
        self.parent = parent
        self.key = 0
        self.blocks = []
        self.entries = []   # (dirent bytes, name)


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--size-blocks", type=int, default=1600)
    ap.add_argument("--volume", default="M7TEST")
    ap.add_argument("--src-dir", default="", help="also write expected ProDOS logical contents here")
    a = ap.parse_args(argv)

    total = a.size_blocks
    img = bytearray(total * BLOCK)
    alloc = Alloc(total, start=7)
    # volume directory blocks 2..5, bitmap block 6
    for b in range(0, 7):
        alloc.used.add(b)

    root = Dir(a.volume, None)
    root.key = 2
    root.blocks = [2, 3, 4, 5]

    # source data
    rc_conf = b"VIDMODE=80\nENABLE_DMESG=YES\n"
    hello = b"hello from pdcp\n"
    name15 = b"ABCDEFGHIJKLMNO"                     # 15-char ProDOS name
    mid = bytes((i * 13 + 7) & 0xFF for i in range(10 * 1024))
    big = bytes((i * 29 + 11) & 0xFF for i in range(200 * 1024))
    msgs = bytes((i * 5 + 1) & 0xFF for i in range(1500))

    # subdirs
    bin_d = Dir("BIN", root)
    etc_d = Dir("ETC", root)
    usr_d = Dir("USR", root)
    log_d = Dir("LOG", usr_d)
    for d in (bin_d, etc_d, usr_d, log_d):
        d.blocks = alloc.blocks(dir_block_count(len(d.entries)))
        d.key = d.blocks[0]

    # files
    root.entries.append((dirent(STOR_SEED, "HELLO", FT_BIN, *write_file(img, alloc, hello), aux=0x0800, header_ptr=root.key), "HELLO"))
    bin_d.entries.append((dirent(STOR_SAP, "MID.BIN", FT_BIN, *write_file(img, alloc, mid, sparse={5}), aux=0x0800, header_ptr=bin_d.key), "MID.BIN"))
    bin_d.entries.append((dirent(STOR_TREE, "BIG.BIN", FT_BIN, *write_file(img, alloc, big, force_tree=True, sparse={50, 300}), aux=0x0800, header_ptr=bin_d.key), "BIG.BIN"))
    bin_d.entries.append((dirent(STOR_SEED, "EMPTY", FT_TXT, 0, 0, 0, header_ptr=bin_d.key), "EMPTY"))
    etc_d.entries.append((dirent(STOR_SEED, "RC.CONF", FT_TXT, *write_file(img, alloc, rc_conf), header_ptr=etc_d.key), "RC.CONF"))
    etc_d.entries.append((dirent(STOR_SEED, name15, FT_TXT, *write_file(img, alloc, name15), header_ptr=etc_d.key), name15))
    log_d.entries.append((dirent(STOR_SAP, "MESSAGES", FT_TXT, *write_file(img, alloc, msgs), header_ptr=log_d.key), "MESSAGES"))

    # subdir entries in parents
    for d in (bin_d, etc_d, usr_d):
        nblocks = len(d.blocks)
        root.entries.append((dirent(STOR_SUB, d.name, FT_DIR, d.key, nblocks, 512, header_ptr=root.key), d.name))
    usr_d.entries.append((dirent(STOR_SUB, "LOG", FT_DIR, log_d.key, len(log_d.blocks), 512, header_ptr=usr_d.key), "LOG"))

    # fill directories
    def fill(d):
        blocks = [bytearray(BLOCK) for _ in d.blocks]
        for i, bnum in enumerate(d.blocks):
            struct.pack_into("<H", blocks[i], 2, d.blocks[i + 1] if i + 1 < len(d.blocks) else 0)
            if i > 0:
                struct.pack_into("<H", blocks[i], 0, d.blocks[i - 1])
        hdr = dir_header(STOR_VOLHDR if d.parent is None else STOR_SUBHDR, d.name,
                         6 if d.parent is None else d.parent.key, total)
        struct.pack_into("<H", hdr, 33, len(d.entries))
        blocks[0][4:4 + ENTRY_LEN] = hdr
        write_entries(blocks, [e for e, _ in d.entries], 0)
        for i, bnum in enumerate(d.blocks):
            img[bnum * BLOCK:(bnum + 1) * BLOCK] = blocks[i]

    for d in (log_d, usr_d, etc_d, bin_d, root):
        fill(d)

    # bitmap: bit=1 means free
    bm = bytearray(BLOCK)
    for i in range(total):
        if i not in alloc.used:
            bm[i // 8] |= 1 << (i % 8)
    img[6 * BLOCK:7 * BLOCK] = bm

    with open(a.out, "wb") as f:
        f.write(bytes(img))
    if a.src_dir:
        os.makedirs(a.src_dir, exist_ok=True)
        srcs = [
            ("HELLO", hello),
            ("BIN/MID.BIN", sparsify(mid, {5})),
            ("BIN/BIG.BIN", sparsify(big, {50, 300})),
            ("BIN/EMPTY", b""),
            ("ETC/RC.CONF", rc_conf),
            ("ETC/ABCDEFGHIJKLMNO", name15),
            ("USR/LOG/MESSAGES", msgs),
        ]
        for path, data in srcs:
            with open(os.path.join(a.src_dir, path.replace("/", "_")), "wb") as f:
                f.write(data)
        print("mkprodos: wrote %d expected source files to %s" % (len(srcs), a.src_dir))
    print("mkprodos: wrote %s (%d blocks, used %d)" % (a.out, total, len(alloc.used)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
