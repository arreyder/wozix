#!/usr/bin/env python3
"""prep-wpu-sd.py - owner-ready FAT32 SD prep/verify for the WPU module cache.

GH #104 / A2-4134 Slice 1.  Pure Python 3 stdlib (no external deps).

Layout (8.3 uppercase, zero LFN):
  /WPU/<MODID8>/<SHA8>.WPU
  /WPU/MANIFEST.TXT

MODID8 = 8 uppercase hex digits of the wpu_mod_v1 module_id (MSB first)
SHA8   = 8 uppercase hex digits of sha256[0..3] (digest byte 0 first)
version in the manifest is the wpu_mod_v1 header format version (u16 at
offset 4; currently 1), matching the u32 `version` field of the
40-byte RT_LOAD_CACHED request.

Usage:
  scripts/prep-wpu-sd.py prep --dst <card-root> module1.wpu [module2.wpu ...]
  scripts/prep-wpu-sd.py verify --dst <card-root>

`prep` validates the wpu_mod_v1 header/CRC (the full sandbox bytecode
verifier still runs on every Core-0 cache load), computes SHA-256, and
writes each module and MANIFEST.TXT atomically.  `verify` checks every
manifest entry against disk bytes, validates headers, and flags
missing, corrupt, or extra files under /WPU (exit non-zero).
"""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import sys
import tempfile
import zlib

WPU_MAGIC = 0x31555057
WPU_VERSION = 1
WPU_HEADER_LEN = 48
WPU_IMPORT_LEN = 8
WPU_IMPORT_MAX = 8
WPU_CODE_MAX = 4096
WPU_MEM_MAX = 64 * 1024
WPU_STACK_MAX = 256
WPU_FUEL_MAX = 1_000_000
WPU_CAP_KNOWN_MASK = 0x7F
MAX_IMAGE = WPU_HEADER_LEN + WPU_IMPORT_MAX * WPU_IMPORT_LEN + WPU_CODE_MAX

HOST_CAPS = {
    1: 1 << 0,  # CRC32
    2: 1 << 1,  # XOR_FOLD
    3: 1 << 2,  # MEM_READ
    4: 1 << 3,  # MEM_WRITE
    5: 1 << 4,  # REDUCE_SUM
    6: 1 << 5,  # INPUT_LEN
}

PATH_RE = re.compile(r"^/WPU/([0-9A-F]{8})/([0-9A-F]{8})\.WPU$")
MANIFEST_HEADER = (
    "# A2WPU manifest v1 (tab-separated)\n"
    "# module_id\tversion\tsize\tsha256\trelpath\n"
)


def parse_wpu_header(data: bytes) -> dict:
    if len(data) < WPU_HEADER_LEN:
        raise ValueError("truncated wpu_mod_v1 header (%d B < 48)" % len(data))
    (
        magic,
        version,
        header_len,
        module_id,
        code_len,
        mem_ceiling,
        stack_ceiling,
        fuel_budget,
        caps,
        entrypoint,
        code_crc32,
        import_count,
        reserved,
    ) = struct.unpack_from("<IHH10I", data, 0)
    if magic != WPU_MAGIC:
        raise ValueError("bad magic 0x%08X" % magic)
    if version != WPU_VERSION:
        raise ValueError("unsupported wpu_mod version %d" % version)
    if header_len != WPU_HEADER_LEN:
        raise ValueError("bad header_len %d" % header_len)
    if reserved != 0:
        raise ValueError("reserved header word nonzero")
    if not (1 <= code_len <= WPU_CODE_MAX):
        raise ValueError("bad code_len %d" % code_len)
    if not (1 <= mem_ceiling <= WPU_MEM_MAX):
        raise ValueError("bad mem_ceiling %d" % mem_ceiling)
    if not (1 <= stack_ceiling <= WPU_STACK_MAX):
        raise ValueError("bad stack_ceiling %d" % stack_ceiling)
    if not (1 <= fuel_budget <= WPU_FUEL_MAX):
        raise ValueError("bad fuel_budget %d" % fuel_budget)
    if caps & ~WPU_CAP_KNOWN_MASK:
        raise ValueError("unknown caps bits 0x%X" % caps)
    if import_count > WPU_IMPORT_MAX:
        raise ValueError("too many imports %d" % import_count)
    if entrypoint >= code_len:
        raise ValueError("entrypoint outside code")
    code_off = WPU_HEADER_LEN + import_count * WPU_IMPORT_LEN
    total = code_off + code_len
    if len(data) != total:
        raise ValueError("size %d != declared %d" % (len(data), total))
    if len(data) > MAX_IMAGE:
        raise ValueError("image exceeds %d B" % MAX_IMAGE)
    seen = set()
    for i in range(import_count):
        host_id, need_cap = struct.unpack_from(
            "<II", data, WPU_HEADER_LEN + i * WPU_IMPORT_LEN
        )
        want = HOST_CAPS.get(host_id)
        if want is None:
            raise ValueError("unknown import host_id %d" % host_id)
        if need_cap != want:
            raise ValueError("import %d required_cap mismatch" % host_id)
        if not (caps & want):
            raise ValueError("import %d capability not granted" % host_id)
        if host_id in seen:
            raise ValueError("duplicate import %d" % host_id)
        seen.add(host_id)
    code = data[code_off:]
    if (zlib.crc32(code) & 0xFFFFFFFF) != code_crc32:
        raise ValueError("code CRC-32 mismatch")
    return {
        "module_id": module_id,
        "version": version,
        "size": len(data),
        "code_len": code_len,
        "mem_ceiling": mem_ceiling,
        "stack_ceiling": stack_ceiling,
        "fuel_budget": fuel_budget,
        "caps": caps,
        "entrypoint": entrypoint,
        "import_count": import_count,
    }


def format_relpath(module_id: int, sha_digest: bytes) -> str:
    return "/WPU/%08X/%s.WPU" % (module_id, sha_digest[:4].hex().upper())


def validate_relpath(relpath: str) -> re.Match:
    if not isinstance(relpath, str) or len(relpath) != 26:
        raise ValueError("relpath length must be 26")
    m = PATH_RE.fullmatch(relpath)
    if not m:
        raise ValueError("relpath is not strict 8.3 uppercase layout: %r" % relpath)
    return m


def atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists():
        if path.is_symlink() or not path.is_file():
            raise ValueError("destination is not a regular file: %s" % path)
        if path.read_bytes() == data:
            return
        raise ValueError("hash-prefix collision at %s (existing bytes differ)" % path)
    fd, tmp = tempfile.mkstemp(prefix=".tmp-", dir=str(path.parent))
    tmp_path = Path(tmp)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(tmp_path, 0o644)
        os.replace(tmp_path, path)
    except BaseException:
        try:
            tmp_path.unlink()
        except OSError:
            pass
        raise


def parse_manifest(path: Path) -> list:
    if not path.is_file():
        raise ValueError("missing manifest %s" % path)
    entries = []
    seen_paths = set()
    text = path.read_text(encoding="utf-8")
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) != 5:
            raise ValueError("manifest line %d: expected 5 tab fields" % lineno)
        module_hex, ver_s, size_s, sha_hex, relpath = parts
        if not re.fullmatch(r"[0-9A-F]{8}", module_hex):
            raise ValueError("manifest line %d: bad module_id %r" % (lineno, module_hex))
        if not re.fullmatch(r"[0-9]+", ver_s):
            raise ValueError("manifest line %d: bad version %r" % (lineno, ver_s))
        if not re.fullmatch(r"[0-9]+", size_s):
            raise ValueError("manifest line %d: bad size %r" % (lineno, size_s))
        version = int(ver_s, 10)
        size = int(size_s, 10)
        if version > 0xFFFFFFFF:
            raise ValueError("manifest line %d: version out of range" % lineno)
        if not (WPU_HEADER_LEN <= size <= MAX_IMAGE):
            raise ValueError("manifest line %d: size out of range" % lineno)
        if not re.fullmatch(r"[0-9a-f]{64}", sha_hex):
            raise ValueError("manifest line %d: bad sha256 %r" % (lineno, sha_hex))
        if relpath in seen_paths:
            raise ValueError("manifest line %d: duplicate relpath" % lineno)
        seen_paths.add(relpath)
        m = validate_relpath(relpath)
        module_id = int(module_hex, 16)
        if m.group(1) != module_hex:
            raise ValueError("manifest line %d: relpath module_id mismatch" % lineno)
        if m.group(2) != sha_hex[:8].upper():
            raise ValueError("manifest line %d: relpath sha prefix mismatch" % lineno)
        entries.append(
            {
                "module_id": module_id,
                "module_hex": module_hex,
                "version": version,
                "size": size,
                "sha256": sha_hex,
                "relpath": relpath,
            }
        )
    return entries


def cmd_prep(args) -> int:
    dst = Path(args.dst)
    wpu_dir = dst / "WPU"
    pending = []
    for name in args.modules:
        src = Path(name)
        try:
            data = src.read_bytes()
        except OSError as exc:
            raise ValueError("cannot read %s: %s" % (name, exc)) from exc
        meta = parse_wpu_header(data)
        digest_bytes = hashlib.sha256(data).digest()
        digest_hex = digest_bytes.hex()
        relpath = format_relpath(meta["module_id"], digest_bytes)
        validate_relpath(relpath)
        pending.append((relpath, data, meta, digest_hex))
    wpu_dir.mkdir(parents=True, exist_ok=True)
    records = {}
    for relpath, data, meta, digest_hex in pending:
        target = dst / relpath.lstrip("/")
        atomic_write(target, data)
        records[relpath] = (
            "%08X\t%d\t%d\t%s\t%s"
            % (meta["module_id"], meta["version"], len(data), digest_hex, relpath)
        )
    lines = [MANIFEST_HEADER]
    for relpath in sorted(records):
        lines.append(records[relpath] + "\n")
    manifest = "".join(lines).encode("ascii")
    atomic_write(wpu_dir / "MANIFEST.TXT", manifest)
    print(
        "prep: OK %d module(s), manifest %s"
        % (len(records), wpu_dir / "MANIFEST.TXT")
    )
    return 0


def cmd_verify(args) -> int:
    dst = Path(args.dst)
    wpu_dir = dst / "WPU"
    manifest_path = wpu_dir / "MANIFEST.TXT"
    errors = []
    try:
        entries = parse_manifest(manifest_path)
    except (OSError, UnicodeDecodeError, ValueError) as exc:
        print("verify: FAIL: %s" % exc, file=sys.stderr)
        return 1
    listed = set()
    for e in entries:
        rel = e["relpath"]
        listed.add(rel)
        target = dst / rel.lstrip("/")
        if not target.is_file() or target.is_symlink():
            errors.append("missing: %s" % rel)
            continue
        try:
            data = target.read_bytes()
        except OSError as exc:
            errors.append("unreadable: %s (%s)" % (rel, exc))
            continue
        if len(data) != e["size"]:
            errors.append(
                "size mismatch: %s got %d want %d" % (rel, len(data), e["size"])
            )
        if hashlib.sha256(data).hexdigest() != e["sha256"]:
            errors.append("sha256 mismatch: %s" % rel)
        try:
            meta = parse_wpu_header(data)
        except ValueError as exc:
            errors.append("invalid header: %s (%s)" % (rel, exc))
        else:
            if meta["module_id"] != e["module_id"]:
                errors.append("module_id mismatch: %s" % rel)
            if meta["version"] != e["version"]:
                errors.append("version mismatch: %s" % rel)
    if wpu_dir.is_dir():
        for p in sorted(wpu_dir.rglob("*")):
            if p.is_dir():
                continue
            rel = "/" + p.relative_to(dst).as_posix()
            if rel == "/WPU/MANIFEST.TXT":
                continue
            if rel not in listed:
                errors.append("extra: %s" % rel)
    else:
        errors.append("missing /WPU directory")
    if errors:
        for err in errors:
            print("verify: FAIL: %s" % err, file=sys.stderr)
        return 1
    print("verify: OK (%d entries)" % len(entries))
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p_prep = sub.add_parser("prep", help="validate and copy .wpu modules + manifest")
    p_prep.add_argument("--dst", required=True, help="SD card root directory")
    p_prep.add_argument("modules", nargs="+", help="raw .wpu module binaries")
    p_prep.set_defaults(func=cmd_prep)
    p_verify = sub.add_parser("verify", help="verify /WPU/MANIFEST.TXT against disk")
    p_verify.add_argument("--dst", required=True, help="SD card root directory")
    p_verify.set_defaults(func=cmd_verify)
    args = ap.parse_args(argv)
    try:
        return args.func(args)
    except (OSError, ValueError) as exc:
        print("prep-wpu-sd.py: error: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
