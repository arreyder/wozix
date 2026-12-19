#!/usr/bin/env python3
"""extract-a21891-dumps.py — pull the two a21891 guest text dumps out of
an a2emu65 `--dump main:0x6000:0x2000` log.

The 65C02 harness writes scenario A at $6000 and scenario B at $7000,
each as a 2-byte little-endian length followed by NUL-terminated text.
"""

import sys


def main(argv):
    if len(argv) != 3:
        print("usage: extract-a21891-dumps.py <dump> <out-a> <out-b>",
              file=sys.stderr)
        return 2
    raw = open(argv[0], "r", errors="replace").read()
    line = [l for l in raw.splitlines() if l.startswith("main:$6000:")]
    if not line:
        print("extract-a21891-dumps: no main:$6000: dump line", file=sys.stderr)
        return 1
    b = bytes(int(x, 16) for x in line[0].split(":", 2)[2].split())
    na = b[0] | (b[1] << 8)
    nb = b[0x1000] | (b[0x1000 + 1] << 8)
    open(argv[1], "wb").write(b[2:2 + na])
    open(argv[2], "wb").write(b[0x1000 + 2:0x1000 + 2 + nb])
    print("guest: A bytes=%d B bytes=%d" % (na, nb))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
