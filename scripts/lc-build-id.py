#!/usr/bin/env python3
"""Compute a deterministic 32-bit Language Card overlay build ID.

Hashes logical tag + file contents (never absolute paths or timestamps):
- application source and LC overlay startup/linker/driver files
- libmaux.a archive members (member name + payload only; ar mtime/uid/gid ignored)
- resolved compiler and linker binary contents (via realpath)
- explicit build flags string

Prints an 8-hex-digit non-zero build ID suitable for:
  -Wl,--defsym=__maux_lc_build_id=0x<id>
"""
import argparse
import hashlib
import os
from pathlib import Path
import sys


def feed_record(h, tag: str, data: bytes) -> None:
    tag_b = tag.encode("utf-8")
    h.update(f"{len(tag_b)}:".encode("ascii") + tag_b + f":{len(data)}:".encode("ascii"))
    h.update(data)
    h.update(b"\n")


def feed_file(h, tag: str, path: Path) -> None:
    real = Path(os.path.realpath(path))
    data = real.read_bytes()
    feed_record(h, tag, data)


def parse_ar_members(data: bytes) -> list[tuple[str, bytes]]:
    """Parse standard GNU/BSD ar archive into (name, payload) pairs, ignoring
    header mtime/uid/gid/mode so build IDs never depend on archive timestamps."""
    if not data.startswith(b"!<arch>\n"):
        return [("raw", data)]
    pos = 8
    strtab = b""
    members: list[tuple[str, bytes]] = []
    n = len(data)
    while pos + 60 <= n:
        hdr = data[pos : pos + 60]
        if hdr[58:60] != b"`\n":
            raise ValueError(f"malformed ar header at offset {pos}")
        raw_name = hdr[0:16].decode("latin1")
        size = int(hdr[48:58].decode("ascii").strip())
        pos += 60
        payload = data[pos : pos + size]
        pos += size + (size & 1)
        name = raw_name.strip()
        if name in ("/", "/SYM64/", "__.SYMDEF", "__.SYMDEF SORTED"):
            continue
        if name == "//":
            strtab = payload
            continue
        if name.startswith("#1/"):
            nlen = int(name[3:])
            name = payload[:nlen].rstrip(b"\x00").decode("latin1")
            payload = payload[nlen:]
        elif name.startswith("/") and name[1:].isdigit():
            off = int(name[1:])
            end = strtab.find(b"/\n", off)
            if end < 0:
                end = strtab.find(b"\n", off)
            if end < 0:
                end = len(strtab)
            name = strtab[off:end].decode("latin1")
        else:
            name = name.rstrip("/")
        # Normalize basename only so archive member paths never leak build dirs
        name = os.path.basename(name)
        members.append((name, payload))
    members.sort(key=lambda item: item[0])
    return members


def feed_archive(h, tag: str, path: Path) -> None:
    real = Path(os.path.realpath(path))
    members = parse_ar_members(real.read_bytes())
    feed_record(h, f"{tag}:count", str(len(members)).encode("ascii"))
    for name, payload in members:
        feed_record(h, f"{tag}:{name}", payload)


def compute_build_id(
    *,
    source: Path,
    crt0: Path,
    ldscript: Path,
    lib: Path,
    compiler: Path,
    linker: Path | None,
    driver: Path | None,
    flags: str,
) -> str:
    h = hashlib.sha256()
    feed_record(h, "schema", b"maux-lc-build-id-v2")
    feed_record(h, "flags", " ".join(flags.split()).encode("utf-8"))
    feed_file(h, "source", source)
    feed_file(h, "crt0", crt0)
    feed_file(h, "ldscript", ldscript)
    if driver is not None:
        feed_file(h, "driver", driver)
    feed_archive(h, "libmaux", lib)
    feed_file(h, "compiler", compiler)
    if linker is not None and linker.exists():
        feed_file(h, "linker", linker)
    bid = h.hexdigest()[:8]
    if bid == "00000000":
        bid = "00000001"
    return bid


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--source", required=True, type=Path)
    ap.add_argument("--crt0", required=True, type=Path)
    ap.add_argument("--ldscript", required=True, type=Path)
    ap.add_argument("--lib", required=True, type=Path)
    ap.add_argument("--compiler", required=True, type=Path)
    ap.add_argument("--linker", type=Path, default=None)
    ap.add_argument("--driver", type=Path, default=None)
    ap.add_argument("--flags", default="")
    args = ap.parse_args(argv)
    print(
        compute_build_id(
            source=args.source,
            crt0=args.crt0,
            ldscript=args.ldscript,
            lib=args.lib,
            compiler=args.compiler,
            linker=args.linker,
            driver=args.driver,
            flags=args.flags,
        )
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
