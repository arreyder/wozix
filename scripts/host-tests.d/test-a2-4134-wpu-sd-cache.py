#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4134: HOST tests for GH #104 Slice 1 Core-0 MicroSD WPU module cache.

Pure host, 0 MAME, 0 hardware, 0 flashing:
  * compiles and runs firmware/wpu-rp2350/tests/test_wpu_sd_cache.c
    with -Wall -Wextra -Werror -pedantic (plain and ASan/UBSan);
  * exercises scripts/prep-wpu-sd.py prep + verify on real wpu_mod_v1
    fixtures in temporary directories, including tamper/missing/extra
    detection and invalid-input rejection;
  * cleans every temporary directory on exit.
"""
from __future__ import annotations

import errno
import hashlib
import importlib.util
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
PREP = ROOT / "scripts" / "prep-wpu-sd.py"
C_TEST = ROOT / "firmware/wpu-rp2350/tests/test_wpu_sd_cache.c"
C_SRC = [
    ROOT / "firmware/wpu-rp2350/src/wpu_sd_cache.c",
    ROOT / "firmware/wpu-rp2350/src/wpu_a2pico2_slot1_fast.c",
    ROOT / "firmware/wpu-runtime/src/wpu_verify.c",
    C_TEST,
]
INC = [
    "-I", str(ROOT / "firmware/wpu-rp2350/include"),
    "-I", str(ROOT / "firmware/wpu-runtime/include"),
]
CFLAGS = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic"]


def run(cmd, **kw):
    return subprocess.run(
        [str(c) for c in cmd], capture_output=True, text=True, timeout=120, **kw
    )


def build_module(module_id: int, code: bytes, *, version: int = 1) -> bytes:
    """Independent wpu_mod_v1 fixture builder (valid header + CRC)."""
    hdr = struct.pack(
        "<IHH10I",
        0x31555057,          # magic
        version,             # version
        48,                  # header_len
        module_id,           # module_id
        len(code),           # code_len
        16,                  # mem_ceiling
        8,                   # stack_ceiling
        100,                 # fuel_budget
        0,                   # caps
        0,                   # entrypoint
        zlib.crc32(code) & 0xFFFFFFFF,
        0,                   # import_count
        0,                   # reserved
    )
    assert len(hdr) == 48
    return hdr + code


def build_c_tests(td: Path) -> None:
    td.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get("CC", "cc")
    plain = td / "test_wpu_sd_cache_plain"
    r = run([cc, *CFLAGS, *INC, *C_SRC, "-o", plain])
    if r.returncode != 0:
        raise AssertionError("plain C build failed:\n%s\n%s" % (r.stdout, r.stderr))
    rr = run([plain])
    if rr.returncode != 0:
        raise AssertionError("plain C tests failed:\n%s\n%s" % (rr.stdout, rr.stderr))
    if "test_wpu_sd_cache: PASS" not in rr.stdout or "failures=0" not in rr.stdout:
        raise AssertionError("plain C test PASS marker missing:\n%s" % rr.stdout)
    print("C plain: " + rr.stdout.strip())

    san = td / "test_wpu_sd_cache_san"
    r = run(
        [cc, *CFLAGS, "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all", "-g", *INC, *C_SRC, "-o", san]
    )
    if r.returncode != 0:
        raise AssertionError("ASan/UBSan C build failed:\n%s\n%s" % (r.stdout, r.stderr))
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=0"
    env["UBSAN_OPTIONS"] = "halt_on_error=1"
    rr = run([san], env=env)
    if rr.returncode != 0:
        raise AssertionError(
            "ASan/UBSan C tests failed:\n%s\n%s" % (rr.stdout, rr.stderr)
        )
    if "test_wpu_sd_cache: PASS" not in rr.stdout or "failures=0" not in rr.stdout:
        raise AssertionError("ASan/UBSan PASS marker missing:\n%s" % rr.stdout)
    print("C ASan/UBSan: " + rr.stdout.strip())


def test_prep_verify(td: Path) -> None:
    src = td / "src"
    src.mkdir()
    code_a = bytes([0x01, 0x2A, 0x00, 0x00, 0x00, 0x15])
    code_b = bytes([0x01, 0x07, 0x00, 0x00, 0x00, 0x15])
    mod_a = build_module(0x0000002A, code_a)
    mod_b = build_module(0xDEADBEEF, code_b)
    mod_a_p = src / "a.wpu"
    mod_b_p = src / "b.wpu"
    mod_a_p.write_bytes(mod_a)
    mod_b_p.write_bytes(mod_b)

    card = td / "card"
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card,
             mod_a_p, mod_b_p])
    if r.returncode != 0:
        raise AssertionError("prep failed:\n%s\n%s" % (r.stdout, r.stderr))
    sha_a = hashlib.sha256(mod_a).hexdigest()
    sha_b = hashlib.sha256(mod_b).hexdigest()
    rel_a = "/WPU/0000002A/%s.WPU" % sha_a[:8].upper()
    rel_b = "/WPU/DEADBEEF/%s.WPU" % sha_b[:8].upper()
    for rel, blob in ((rel_a, mod_a), (rel_b, mod_b)):
        p = card / rel.lstrip("/")
        assert p.is_file(), "missing %s" % rel
        assert p.read_bytes() == blob, "bytes mismatch %s" % rel
    manifest_p = card / "WPU" / "MANIFEST.TXT"
    assert manifest_p.is_file(), "manifest missing"
    manifest = manifest_p.read_text(encoding="utf-8")
    for field in ("module_id", "version", "size", "sha256", "relpath"):
        assert field in manifest, "manifest missing field %s" % field
    for mod_hex, blob, sha_hex, rel in (
        ("0000002A", mod_a, sha_a, rel_a),
        ("DEADBEEF", mod_b, sha_b, rel_b),
    ):
        row = "%s\t1\t%d\t%s\t%s" % (mod_hex, len(blob), sha_hex, rel)
        assert row in manifest, "manifest row missing: %s" % row
    assert not list((card / "WPU").rglob("*.TMP")), "leftover temp files"
    assert not list((card / "WPU").rglob(".tmp-*")), "leftover legacy temp files"
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    if r.returncode != 0:
        raise AssertionError("verify failed:\n%s\n%s" % (r.stdout, r.stderr))
    assert "verify: OK (2 entries)" in r.stdout, r.stdout
    print("prep/verify: PASS (two modules, canonical 8.3 paths, manifest fields)")

    # Idempotent prep (same bytes).
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card,
             mod_a_p, mod_b_p])
    assert r.returncode == 0, (r.stdout, r.stderr)
    assert run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card]).returncode == 0

    # Corrupt a cached module: verify must fail and name hash/header damage.
    target_a = card / rel_a.lstrip("/")
    original = target_a.read_bytes()
    bad = bytearray(original)
    bad[-1] ^= 0x01
    target_a.write_bytes(bytes(bad))
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    assert r.returncode != 0, "corrupt module accepted"
    assert "verify: FAIL" in r.stderr + r.stdout, (r.stdout, r.stderr)
    assert "sha256 mismatch" in r.stderr + r.stdout, (r.stdout, r.stderr)
    target_a.write_bytes(original)
    assert run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card]).returncode == 0
    print("verify: PASS corruption detection")

    # Missing file detection.
    target_a.unlink()
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    assert r.returncode != 0 and "missing:" in r.stderr + r.stdout, (r.stdout, r.stderr)
    target_a.write_bytes(original)
    assert run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card]).returncode == 0
    print("verify: PASS missing-file detection")

    # Extra file detection under /WPU.
    extra = card / "WPU" / "EXTRA.TXT"
    extra.write_text("not in manifest\n", encoding="ascii")
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    assert r.returncode != 0 and "extra:" in r.stderr + r.stdout, (r.stdout, r.stderr)
    extra.unlink()
    assert run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card]).returncode == 0
    print("verify: PASS extra-file detection")

    # Manifest tamper (wrong digest) and malformed manifest detection.
    manifest_saved = manifest_p.read_bytes()
    manifest_p.write_text(
        manifest.replace(sha_a, "0" * 64), encoding="ascii"
    )
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    assert r.returncode != 0, "tampered manifest accepted"
    manifest_p.write_text("not a manifest line\n", encoding="ascii")
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    assert r.returncode != 0, "malformed manifest accepted"
    manifest_p.write_bytes(manifest_saved)
    assert run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card]).returncode == 0
    print("verify: PASS manifest tamper rejection")

    # Missing manifest fails closed.
    card_alt = td / "card_alt"
    shutil.copytree(card, card_alt)
    (card_alt / "WPU" / "MANIFEST.TXT").unlink()
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card_alt])
    assert r.returncode != 0 and "manifest" in (r.stdout + r.stderr).lower()
    print("verify: PASS missing-manifest failure")

    # Invalid wpu_mod_v1 input rejected and writes nothing.
    bad_in = src / "bad.wpu"
    bad_in.write_bytes(b"\x00" * 54)
    card_bad = td / "card_bad"
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card_bad, bad_in])
    assert r.returncode != 0, "invalid module accepted by prep"
    assert not card_bad.exists(), "invalid prep wrote output tree"
    # Truncated / oversized / CRC-bad header validation.
    for label, blob in (
        ("truncated", mod_a[:20]),
        ("bad_crc", mod_a[:-1] + bytes([mod_a[-1] ^ 0x01])),
        ("oversized", build_module(1, b"\x00" * 4096) + b"\x00"),
    ):
        p = src / ("bad_%s.wpu" % label)
        p.write_bytes(blob)
        out = td / ("card_bad_%s" % label)
        r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", out, p])
        assert r.returncode != 0, "%s module accepted" % label
        assert not out.exists(), "%s wrote output" % label
    print("prep: PASS invalid/truncated/CRC-bad/oversized rejection")


def load_prep_module():
    spec = importlib.util.spec_from_file_location("prep_wpu_sd", PREP)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def test_prep_update_contract(td: Path) -> None:
    src = td / "update_src"
    src.mkdir()
    mod_a = build_module(0x0000002A, bytes([0x01, 0x2A, 0x00, 0x00, 0x00, 0x15]))
    mod_b = build_module(0xDEADBEEF, bytes([0x01, 0x07, 0x00, 0x00, 0x00, 0x15]))
    mod_c = build_module(0x00000043, bytes([0x01, 0x0C, 0x00, 0x00, 0x00, 0x15]))
    mod_b2 = build_module(0xDEADBEEF, bytes([0x01, 0x08, 0x00, 0x00, 0x00, 0x15]))
    paths = {}
    for name, blob in (("a", mod_a), ("b", mod_b), ("c", mod_c), ("b2", mod_b2)):
        p = src / (name + ".wpu")
        p.write_bytes(blob)
        paths[name] = p
    card = td / "card_update"
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card,
             paths["a"], paths["b"]])
    assert r.returncode == 0, (r.stdout, r.stderr)

    # Second prep with an added module merges the existing verified manifest
    # and succeeds instead of crashing on MANIFEST.TXT.
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card,
             paths["c"]])
    assert r.returncode == 0, (r.stdout, r.stderr)
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    assert r.returncode == 0, (r.stdout, r.stderr)
    assert "verify: OK (3 entries)" in r.stdout, r.stdout

    # Incremental update (new content-addressed version) keeps prior entries.
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card,
             paths["b2"]])
    assert r.returncode == 0, (r.stdout, r.stderr)
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    assert r.returncode == 0 and "verify: OK (4 entries)" in r.stdout, (r.stdout, r.stderr)

    # A stale strict 8.3 .WPU orphan from an interrupted prep is pruned.
    orphan = card / "WPU" / "DEADBEEF" / "00000000.WPU"
    orphan.write_bytes(b"orphan")
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    assert r.returncode != 0 and "extra:" in (r.stdout + r.stderr), (r.stdout, r.stderr)
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card,
             paths["c"]])
    assert r.returncode == 0, (r.stdout, r.stderr)
    assert not orphan.exists(), "stale orphan was not pruned"
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card])
    assert r.returncode == 0 and "verify: OK (4 entries)" in r.stdout, (r.stdout, r.stderr)

    # Invalid existing manifest fails closed before writing a new module.
    manifest_p = card / "WPU" / "MANIFEST.TXT"
    broken = b"not a manifest line\n"
    manifest_p.write_bytes(broken)
    mod_d = build_module(0x00000044, bytes([0x01, 0x0D, 0x00, 0x00, 0x00, 0x15]))
    d_p = src / "d.wpu"
    d_p.write_bytes(mod_d)
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card, d_p])
    assert r.returncode != 0, (r.stdout, r.stderr)
    assert manifest_p.read_bytes() == broken, "broken manifest was modified"
    sha_d = hashlib.sha256(mod_d).hexdigest()
    assert not (card / "WPU" / "00000044" / (sha_d[:8].upper() + ".WPU")).exists()
    print("prep update: PASS (incremental add/update merge, orphan prune, invalid-manifest fail-closed)")


def test_prep_prewrite_conflict(td: Path) -> None:
    src = td / "conflict_src"
    src.mkdir()
    mod_a = build_module(0x0000002A, bytes([0x01, 0x2A, 0x00, 0x00, 0x00, 0x15]))
    mod_b = build_module(0xDEADBEEF, bytes([0x01, 0x07, 0x00, 0x00, 0x00, 0x15]))
    a_p = src / "a.wpu"
    b_p = src / "b.wpu"
    a_p.write_bytes(mod_a)
    b_p.write_bytes(mod_b)
    card = td / "card_conflict"
    sha_a = hashlib.sha256(mod_a).hexdigest()
    sha_b = hashlib.sha256(mod_b).hexdigest()
    conflict = card / "WPU" / "DEADBEEF" / (sha_b[:8].upper() + ".WPU")
    conflict.parent.mkdir(parents=True)
    conflict.write_bytes(b"different-existing-bytes")
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card, a_p, b_p])
    assert r.returncode != 0, (r.stdout, r.stderr)
    assert "existing bytes differ" in (r.stdout + r.stderr), (r.stdout, r.stderr)
    # No earlier pending module may be written before the collision is found.
    target_a = card / "WPU" / "0000002A" / (sha_a[:8].upper() + ".WPU")
    assert not target_a.exists(), "partial batch wrote earlier module before collision"
    assert not (card / "WPU" / "MANIFEST.TXT").exists(), "partial batch wrote manifest"
    assert conflict.read_bytes() == b"different-existing-bytes"
    print("prep prewrite: PASS (collision rejects before any write)")


def test_fat32_and_symlink_controls(td: Path) -> None:
    prep = load_prep_module()
    card = td / "card_controls"
    target = card / "WPU" / "0000002A" / "DEADBEEF.WPU"
    seen_tmp = []
    seen_chmod = []
    orig_chmod = prep.os.chmod
    orig_replace = prep.os.replace

    def capture_replace(src, dst):
        name = Path(src).name
        assert re.fullmatch(r"[0-9A-F]{8}\.TMP", name), "non-8.3 temp name %r" % name
        seen_tmp.append(name)
        return orig_replace(src, dst)

    def eperm_chmod(path, mode):
        seen_chmod.append(Path(path).name)
        raise PermissionError(errno.EPERM, "Operation not permitted", str(path))

    prep.os.replace = capture_replace
    prep.os.chmod = eperm_chmod
    try:
        prep.atomic_write(target, b"hello")
    finally:
        prep.os.chmod = orig_chmod
        prep.os.replace = orig_replace
    assert target.read_bytes() == b"hello"
    assert seen_tmp and seen_tmp[0] == seen_chmod[0]
    assert not list(target.parent.rglob("*.TMP")), "temp file was not removed"

    # ENOTSUP chmod is likewise tolerated (FAT32/some FUSE mounts).
    def enotsup_chmod(path, mode):
        raise OSError(errno.ENOTSUP, "Operation not supported", str(path))

    prep.os.chmod = enotsup_chmod
    try:
        prep.atomic_write(target, b"world", allow_replace=True)
    finally:
        prep.os.chmod = orig_chmod
    assert target.read_bytes() == b"world"
    try:
        prep.atomic_write(target, b"other", allow_replace=False)
        raise AssertionError("allow_replace=False overwrote a differing target")
    except ValueError as exc:
        assert "existing bytes differ" in str(exc)
    assert target.read_bytes() == b"world"

    # Symlink destinations are rejected even with allow_replace=True.
    link = card / "WPU" / "LINK.TXT"
    link.symlink_to(target)
    try:
        prep.atomic_write(link, b"new", allow_replace=True)
        raise AssertionError("symlink destination accepted")
    except ValueError as exc:
        assert "regular file" in str(exc)
    link.unlink()

    # Manifest symlink and directory symlink fail verify (and prep fails closed).
    src = td / "sym_src"
    src.mkdir()
    mod = build_module(0x0000002A, bytes([0x01, 0x2A, 0x00, 0x00, 0x00, 0x15]))
    mod_p = src / "a.wpu"
    mod_p.write_bytes(mod)
    card_sym = td / "card_sym"
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card_sym, mod_p])
    assert r.returncode == 0, (r.stdout, r.stderr)
    manifest_p = card_sym / "WPU" / "MANIFEST.TXT"
    real_manifest = card_sym / "WPU" / "MANIFEST.REAL"
    manifest_p.rename(real_manifest)
    manifest_p.symlink_to(real_manifest.name)
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card_sym])
    assert r.returncode != 0 and "manifest" in (r.stdout + r.stderr).lower()
    r = run([sys.executable, "-I", "-B", PREP, "prep", "--dst", card_sym, mod_p])
    assert r.returncode != 0, (r.stdout, r.stderr)
    manifest_p.unlink()
    real_manifest.rename(manifest_p)
    assert run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card_sym]).returncode == 0
    dir_link = card_sym / "WPU" / "LINK"
    dir_link.symlink_to(card_sym / "WPU", target_is_directory=True)
    r = run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card_sym])
    assert r.returncode != 0 and "extra: /WPU/LINK" in (r.stdout + r.stderr), (r.stdout, r.stderr)
    dir_link.unlink()
    assert run([sys.executable, "-I", "-B", PREP, "verify", "--dst", card_sym]).returncode == 0
    print("prep controls: PASS (8.3 temp name, EPERM/ENOTSUP chmod, allow_replace, symlink guards)")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="a2-4134-") as tmp:
        td = Path(tmp)
        build_c_tests(td / "c")
        test_prep_verify(td)
        test_prep_update_contract(td)
        test_prep_prewrite_conflict(td)
        test_fat32_and_symlink_controls(td)
    print("A2-4134_WPU_SD_CACHE PASS")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print("A2-4134_WPU_SD_CACHE FAIL: %s" % exc, file=sys.stderr)
        sys.exit(1)
