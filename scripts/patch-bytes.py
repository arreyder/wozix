#!/usr/bin/env python3
"""Replace one exact byte sequence in a file, refusing anything ambiguous.

    patch-bytes.py FILE OLDHEX NEWHEX

OLDHEX must occur exactly once and NEWHEX must be the same length, so a
patch can never land on a different build of the file by accident.
"""
import sys


def main():
    path, old, new = sys.argv[1], bytes.fromhex(sys.argv[2]), bytes.fromhex(sys.argv[3])
    if len(old) != len(new):
        sys.exit("patch-bytes: old and new differ in length")
    data = bytearray(open(path, "rb").read())
    n = data.count(old)
    if n != 1:
        sys.exit(f"patch-bytes: {path}: expected sequence found {n} times, want 1")
    i = data.find(old)
    data[i:i + len(old)] = new
    open(path, "wb").write(data)
    print(f"patch-bytes: {path}: {len(old)} bytes at offset {i:#x}")


if __name__ == "__main__":
    main()
