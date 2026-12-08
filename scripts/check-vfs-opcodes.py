#!/usr/bin/env python3
"""HOST drift check: VFS opcode numbers in the M7 docs vs vfs_disp.h (A2-605).

  scripts/check-vfs-opcodes.py --header os/maux/vfs/vfs_disp.h \
      --doc docs/architecture/minix-v2-phase4-pmli-map.md [--doc ...]

Parses `#define VFS_<NAME> 0x<NN>` from the header, then every doc table
row after the `<!-- VFS-OPCODE-TABLE` anchor, pairing each `VFS_<NAME>`
with the backticked `(0x<NN>)` on the same row. Any name missing from the
header, any number mismatch, or any header opcode absent from the table
fails loudly (exit 1) naming file:row. Python stdlib only, zero MAME.
"""
import argparse
import re
import sys

HDR = re.compile(r"#define\s+(VFS_[A-Z0-9_]+)\s+0x([0-9A-Fa-f]+)")
ANCHOR = "<!-- VFS-OPCODE-TABLE"
NAME = re.compile(r"`(VFS_[A-Z0-9_]+)`")
NUM = re.compile(r"`0x([0-9A-Fa-f]+)`")


def read_header(path):
    ops = {}
    with open(path, encoding="utf-8") as f:
        for ln in f:
            m = HDR.search(ln)
            if m:
                ops[m.group(1)] = int(m.group(2), 16)
    if not ops:
        return None, f"{path}: no VFS_* defines found"
    return ops, ""


# Opcodes with no MLI row in the map (documented absences, not gaps).
EXPECTED_ABSENT = {
    "VFS_MOUNT": "mount-time, no MLI call maps to it",
    "VFS_RMDIR": "no MLI row maps to it yet",
    "VFS_SEEK": "marks are shim-side ($CE/$CF row), never a dispatcher op",
}


def check_doc(path, ops):
    fails = []
    try:
        text = open(path, encoding="utf-8").read()
    except OSError as e:
        return [f"{path}: cannot read ({e})"]
    ai = text.find(ANCHOR)
    if ai < 0:
        return [f"{path}: VFS-OPCODE-TABLE anchor missing"]
    seen = {}
    for i, line in enumerate(text[ai:].splitlines(), 1):
        if not line.lstrip().startswith("|"):
            continue
        # Positional pairing: a number belongs to the name that precedes
        # it. Names with no following number are prose mentions, skipped.
        marks = [(m.group(1), m.end()) for m in NAME.finditer(line)]
        for j, (nm, end) in enumerate(marks):
            nxt = marks[j + 1][1] if j + 1 < len(marks) else len(line)
            m = NUM.search(line, end, nxt)
            if m:
                seen.setdefault(nm, []).append(m.group(1))
    for nm, hxs in seen.items():
        if nm not in ops:
            fails.append(f"{path}: {nm} not defined in header")
            continue
        for hx in hxs:
            if int(hx, 16) != ops[nm]:
                fails.append(
                    f"{path}: {nm} doc says 0x{hx.upper()} "
                    f"but header says 0x{ops[nm]:02X}")
    for nm in sorted(set(ops) - set(seen) - set(EXPECTED_ABSENT)):
        fails.append(f"{path}: header opcode {nm} (0x{ops[nm]:02X}) "
                     f"absent from the doc table")
    return fails


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--header", required=True)
    ap.add_argument("--doc", action="append", default=[])
    a = ap.parse_args(argv)
    ops, err = read_header(a.header)
    if ops is None:
        print(f"check-vfs-opcodes: {err}", file=sys.stderr)
        return 1
    print(f"check-vfs-opcodes: header {a.header}: "
          f"{len(ops)} opcodes " +
          " ".join(f"{k}=0x{v:02X}" for k, v in sorted(ops.items())))
    fails = []
    for d in a.doc:
        f = check_doc(d, ops)
        fails.extend(f)
        print(f"check-vfs-opcodes: doc {d}: "
              f"{len(f)} problem(s)" if f else
              f"check-vfs-opcodes: doc {d}: OK")
    for f in fails:
        print(f"check-vfs-opcodes: FAIL {f}", file=sys.stderr)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
