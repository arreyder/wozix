#!/usr/bin/env python3
"""Fast symbolic 65C02 address & MAME trace annotator for Apple II Lab.

Auto-discovers Merlin32 *_Output.txt (MAUXPLAY/KSEG/CSEG/LSEG), ca65 .lbl
(VRES/VFS), the direct kernel's exact LC page labels (build/direct/obj/
copyin.lbl + bulkio.lbl, A2-1068) and LLVM-MOS LLD .map (msh or --bin <name>)
under --root.  When the LC labels exist, $E000-$E1FF resolves to copyin.s /
bulkio.s and the stale cutseg.s kern/cseg labels for that window are dropped.

Usage:
  a2trace-sym --root /path/to/worktree 9B35 E154 2998 53CB
  a2trace-sym --root /path/to/worktree --bin msh < trace.log
  a2trace-sym --root /path/to/worktree --file trace.log
"""

import argparse
import bisect
from pathlib import Path
import re
import sys

MERLIN_RE = re.compile(
    r"^\s*\d+\s*\|\s*\d+\s+(\S+)\s+(\d+)\s*\|\s*(Code|Data)\s*\|[^|]*\|[^|]*\|[^|]*\|\s*([0-9A-Fa-f]{2})/([0-9A-Fa-f]{4})\s*(?::[^|]*)?\| (.*)$"
)
LBL_RE = re.compile(r"^al\s+[0-9A-Fa-f]{2}([0-9A-Fa-f]{4})\s+\.?(\S+)")
LLD_SYM_RE = re.compile(r"^\s*([0-9A-Fa-f]{4,})\s+[0-9A-Fa-f]{4,}\s+[0-9A-Fa-f]+\s+\d+\s{12,}([A-Za-z_.$][A-Za-z0-9_.$]*)\s*$")
TRACE_PC_RE = re.compile(r"(?:\bpc[=:]\s*\$?|\b0x|\$)([0-9A-Fa-f]{4})\b", re.I)


class SymSpace:
    def __init__(self, name, limit=None):
        self.name = name
        self.limit = limit  # exclusive end: no hit at addr >= limit (A2-1068)
        self.entries = []  # (addr, sym, loc)
        self.exact_loc = {}  # addr -> (file:line, code_preview)
        self._addrs = []

    def add_sym(self, addr, sym, loc=""):
        self.entries.append((addr, sym, loc))

    def add_loc(self, addr, loc):
        if addr not in self.exact_loc:
            self.exact_loc[addr] = loc

    def finalize(self):
        # Deduplicate keeping first meaningful label per address
        self.entries.sort(key=lambda x: x[0])
        self._addrs = [e[0] for e in self.entries]

    def lookup(self, addr):
        loc = self.exact_loc.get(addr, "")
        if self.limit is not None and addr >= self.limit:
            return ""
        if not self._addrs:
            return f"{self.name}({loc})" if loc else ""
        i = bisect.bisect_right(self._addrs, addr) - 1
        if i < 0:
            return f"{self.name}({loc})" if loc else ""
        s_addr, sym, s_loc = self.entries[i]
        off = addr - s_addr
        if off > 0x0800 and not loc:
            return ""
        use_loc = loc or s_loc
        off_s = f"+0x{off:X}" if off else ""
        loc_s = f" ({use_loc})" if use_loc else ""
        return f"{self.name}:{sym}{off_s}{loc_s}"


def parse_merlin(path, space):
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return
    for line in lines:
        m = MERLIN_RE.match(line)
        if not m:
            continue
        src, lineno, _kind, _bank, addr_hex, rest = m.groups()
        addr = int(addr_hex, 16)
        loc = f"{Path(src).name}:{lineno}"
        space.add_loc(addr, loc)
        # First column non-whitespace, not comment '*' or ';'
        if rest and rest[0] not in (" ", "\t", "*", ";"):
            tok = rest.split(None, 1)[0]
            if tok and not tok.startswith(";"):
                space.add_sym(addr, tok, loc)


def parse_ca65_lbl(path, space):
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return
    for line in lines:
        m = LBL_RE.match(line.strip())
        if m:
            addr = int(m.group(1), 16)
            space.add_sym(addr, m.group(2))


def parse_lld_map(path, space):
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return
    for line in lines:
        m = LLD_SYM_RE.match(line)
        if m:
            addr = int(m.group(1), 16)
            if addr <= 0xFFFF:
                space.add_sym(addr, m.group(2))


def load_spaces(root, user_bin="msh"):
    spaces = []
    # A2-1068: the direct kernel stages copyin.s + bulkio.s at the Language
    # Card's $E000-$E1FF (copyin.page).  The Merlin32 listings' $E000+ labels
    # are the non-resident cutseg.s segment for the same window, so the exact
    # ca65 labels (build/direct/obj/*.lbl) claim the page and the stale
    # kern/cseg labels inside it are dropped.
    lc = SymSpace("lc", limit=0xE200)
    for name in ("copyin.lbl", "bulkio.lbl"):
        p = root / "build/direct/obj" / name
        if p.is_file():
            parse_ca65_lbl(p, lc)
    if lc.entries:
        lc.finalize()

    def drop_lc(sp):
        if not lc.entries:
            return sp
        sp.entries = [e for e in sp.entries if not 0xE000 <= e[0] < 0x10000]
        sp.exact_loc = {a: v for a, v in sp.exact_loc.items()
                        if not 0xE000 <= a < 0x10000}
        sp.finalize()
        # a label just below $E000 must not spill into the direct LC page
        sp.limit = 0xE000
        return sp

    # 1. Kernel / CSEG / KSEG / LSEG Merlin32 listings
    maux_build = root / "third_party/src/maux-patched/build"
    kern_files = [
        ("kern", maux_build / "MAUXPLAY.SYSTEM_Output.txt"),
        ("kseg", maux_build / "KSEG_Output.txt"),
        ("cseg", maux_build / "CSEG_Output.txt"),
        ("lseg", maux_build / "LSEG_Output.txt"),
    ]
    for name, p in kern_files:
        if p.is_file():
            sp = SymSpace(name)
            parse_merlin(p, sp)
            sp.finalize()
            if name in ("kern", "cseg"):
                drop_lc(sp)
            if sp.entries or sp.exact_loc:
                spaces.append(sp)
    if lc.entries:
        spaces.append(lc)

    # 2. VRES / Bank-59 VFS ca65 labels
    vfs_lbl = root / "build/maux-vfs/vfsmaux.lbl"
    if vfs_lbl.is_file():
        sp = SymSpace("vres")
        parse_ca65_lbl(vfs_lbl, sp)
        sp.finalize()
        spaces.append(sp)

    # 3. User LLVM-MOS binary map (default msh)
    user_map = root / f"build/bin/maux-llvm/{user_bin}.map"
    if user_map.is_file():
        sp = SymSpace(user_bin)
        parse_lld_map(user_map, sp)
        sp.finalize()
        spaces.append(sp)

    return spaces


def resolve_addr(addr, spaces):
    hits = []
    for sp in spaces:
        r = sp.lookup(addr)
        if r:
            hits.append(r)
    return " | ".join(hits) if hits else "unknown"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", type=Path, default=Path.cwd(), help="worktree root (default: cwd)")
    ap.add_argument("--bin", dest="user_bin", default="msh", help="user binary map name (default: msh)")
    ap.add_argument("--file", type=Path, default=None, help="annotate a trace file")
    ap.add_argument("addrs", nargs="*", help="hex addresses to resolve (e.g. 9B35 $E154 0x53CB)")
    args = ap.parse_args()

    spaces = load_spaces(args.root.resolve(), args.user_bin)
    if not spaces:
        print(f"a2trace-sym: no .lst/.lbl/.map files found under {args.root.resolve()}", file=sys.stderr)
        return 1

    if args.addrs:
        for raw in args.addrs:
            h = raw.strip().lstrip("$")
            if h.lower().startswith("0x"):
                h = h[2:]
            addr = int(h, 16)
            print(f"${addr:04X}  {resolve_addr(addr, spaces)}")
        return 0

    stream = args.file.open("r", encoding="utf-8", errors="replace") if args.file else sys.stdin
    try:
        for line in stream:
            line = line.rstrip("\n")
            pcs = []
            for m in TRACE_PC_RE.finditer(line):
                a = int(m.group(1), 16)
                if a not in pcs:
                    pcs.append(a)
            if pcs:
                notes = [f"${a:04X}={resolve_addr(a, spaces)}" for a in pcs[:2]]
                print(f"{line}   # {' ; '.join(notes)}")
            else:
                print(line)
    finally:
        if args.file:
            stream.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
