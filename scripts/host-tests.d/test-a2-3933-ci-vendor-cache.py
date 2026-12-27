#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3933: offline CI vendor-cache seeding + patched-build freshness unit tests.

Pure HOST, 0 MAME, 0 network:
  * good locked cache files copy offline into maux-patched/vendor/ (no socket);
  * corrupt/wrong-sha cache files are rejected fail-closed and never copied;
  * a missing cache directory degrades cleanly without error;
  * patched-build freshness accepts a matching stamp and rejects stale
    patch/source/head/missing-stamp states.
"""
from __future__ import annotations

import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
SEED = ROOT / "scripts" / "seed-vendor-cache.py"
FRESH = ROOT / "scripts" / "patched-build-freshness.py"
BUILD_SH = ROOT / "os" / "maux" / "build.sh"
WORKSTATION = ROOT / "scripts" / "build-direct-workstation-image.sh"


def load_module(path: Path, name: str):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise AssertionError(f"cannot load {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def make_lock(contents: dict[str, bytes]) -> dict:
    def entry(path: str, key: str) -> dict:
        data = contents[key]
        return {"path": path, "sha256": sha(data), "bytes": len(data)}
    return {
        "artifacts": {
            "merlin": entry("vendor/VALIDATE.PO", "validate"),
            "prodos": {
                "2.5": entry("vendor/ProDOS_2_5_a8.dsk", "prodos25"),
                "2.4": entry("vendor/ProDOS_2_4.dsk", "prodos24"),
            },
            "prodos_carrier": entry("vendor/prodos-basic.po", "carrier"),
        }
    }


def test_vendor_cache():
    module = load_module(SEED, "seed_vendor_cache")
    contents = {
        "validate": b"VALIDATE.PO locked bytes",
        "prodos25": b"ProDOS 2.5 locked disk bytes",
        "prodos24": b"ProDOS 2.4 locked disk bytes",
        "carrier": b"prodos carrier bytes",
    }
    lock = make_lock(contents)
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        tree = base / "maux-patched"
        tree.mkdir()
        (tree / "dependencies.lock.json").write_text(json.dumps(lock), encoding="utf-8")

        # --- good cache: offline copy, flat basenames + nested vendor/ ---
        cache = base / "cache"
        cache.mkdir()
        (cache / "VALIDATE.PO").write_bytes(contents["validate"])
        (cache / "ProDOS_2_4.dsk").write_bytes(contents["prodos24"])
        (cache / "vendor").mkdir()
        (cache / "vendor" / "ProDOS_2_5_a8.dsk").write_bytes(contents["prodos25"])
        # carrier intentionally absent from cache: must be skipped cleanly.

        real_socket, real_urlopen = socket.socket, urllib.request.urlopen

        def no_network(*args, **kwargs):
            raise AssertionError("vendor cache seeding attempted network access")

        socket.socket = no_network
        urllib.request.urlopen = no_network
        out, err = io.StringIO(), io.StringIO()
        try:
            rc = module.seed_vendor_cache(tree, cache, out=out, err=err)
        finally:
            socket.socket, urllib.request.urlopen = real_socket, real_urlopen
        assert rc == 0, (rc, out.getvalue(), err.getvalue())
        for rel, key in (
            ("vendor/VALIDATE.PO", "validate"),
            ("vendor/ProDOS_2_5_a8.dsk", "prodos25"),
            ("vendor/ProDOS_2_4.dsk", "prodos24"),
        ):
            dest = tree / rel
            assert dest.is_file() and dest.read_bytes() == contents[key], rel
        assert not (tree / "vendor/prodos-basic.po").exists()
        before_mtime = (tree / "vendor/VALIDATE.PO").stat().st_mtime_ns
        # idempotent: valid destination is left untouched
        rc = module.seed_vendor_cache(tree, cache, out=io.StringIO(), err=io.StringIO())
        assert rc == 0, rc
        assert (tree / "vendor/VALIDATE.PO").stat().st_mtime_ns == before_mtime
        print("PASS good cache files copied offline (zero network, idempotent)")

        # --- corrupt cache: reject wrong sha fail-closed, still seed good ---
        tree2 = base / "maux-patched-bad"
        tree2.mkdir()
        (tree2 / "dependencies.lock.json").write_text(json.dumps(lock), encoding="utf-8")
        badcache = base / "badcache"
        badcache.mkdir()
        (badcache / "VALIDATE.PO").write_bytes(contents["validate"])
        (badcache / "ProDOS_2_4.dsk").write_bytes(b"corrupted prodos bytes")
        (badcache / "ProDOS_2_5_a8.dsk").write_bytes(contents["prodos25"])
        (badcache / "prodos-basic.po").write_bytes(contents["carrier"])
        result = subprocess.run(
            [sys.executable, "-I", "-B", str(SEED),
             "--maux-tree", str(tree2), "--cache", str(badcache)],
            capture_output=True, text=True, timeout=30,
        )
        assert result.returncode == 1, (result.returncode, result.stdout, result.stderr)
        assert "REJECTED vendor/ProDOS_2_4.dsk" in result.stderr, result.stderr
        assert not (tree2 / "vendor/ProDOS_2_4.dsk").exists()
        assert (tree2 / "vendor/VALIDATE.PO").read_bytes() == contents["validate"]
        assert (tree2 / "vendor/ProDOS_2_5_a8.dsk").read_bytes() == contents["prodos25"]
        print("PASS corrupt cache rejected fail-closed (no wrong-sha copy)")

        # --- missing cache dir: clean no-op without error ---
        tree3 = base / "maux-patched-missing"
        tree3.mkdir()
        (tree3 / "dependencies.lock.json").write_text(json.dumps(lock), encoding="utf-8")
        out3, err3 = io.StringIO(), io.StringIO()
        rc = module.seed_vendor_cache(tree3, base / "no-such-cache", out=out3, err=err3)
        assert rc == 0, (rc, err3.getvalue())
        assert "absent" in out3.getvalue()
        assert not (tree3 / "vendor").exists()
        print("PASS missing cache dir degrades cleanly")


def test_freshness():
    module = load_module(FRESH, "patched_build_freshness")
    base_hex = "599db109a251b7e774198aaeadbb632b77592975"
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "root"
        patched = root / "third_party/src/maux-patched"
        (root / "os/maux").mkdir(parents=True)
        (root / "third_party/patches/maux").mkdir(parents=True)
        (root / "os/maux/build.sh").write_text(
            f"#!/usr/bin/env bash\nMAUX_COMMIT={base_hex}   # test\n", encoding="utf-8"
        )
        p1 = root / "third_party/patches/maux/0001-one.patch"
        p2 = root / "third_party/patches/maux/0002-two.patch"
        p1.write_text("patch one\n", encoding="utf-8")
        p2.write_text("patch two\n", encoding="utf-8")

        (patched / "src/bin").mkdir(parents=True)
        (patched / "inc").mkdir()
        (patched / "build").mkdir()
        (patched / "Makefile").write_text("all:\n", encoding="utf-8")
        src = patched / "src/bin/foo.s"
        src.write_text("; source\n", encoding="utf-8")
        (patched / "inc/zp.equ").write_text("ZP = $E0\n", encoding="utf-8")
        subprocess.run(["git", "init", "-q", str(patched)], check=True)
        subprocess.run(["git", "-C", str(patched), "config", "user.email", "t@t"], check=True)
        subprocess.run(["git", "-C", str(patched), "config", "user.name", "t"], check=True)
        subprocess.run(["git", "-C", str(patched), "add", "Makefile", "src", "inc"], check=True)
        subprocess.run(["git", "-C", str(patched), "commit", "-qm", "base"], check=True)
        play = patched / "build/play.po"
        play.write_bytes(b"play image\n")
        # make all inputs strictly older than play.po
        old = play.stat().st_mtime_ns - 10_000_000_000
        for item in (patched / "Makefile", src, patched / "inc/zp.equ"):
            os.utime(item, ns=(old, old))

        # no stamp -> fail closed
        assert module.check_freshness(root, patched) == 1
        # stamp + check -> fresh
        assert module.write_stamp(root, patched) == 0
        assert module.check_freshness(root, patched) == 0
        print("PASS fresh patched build stamp accepted")

        # source newer than build output -> stale fail
        os.utime(src, ns=(play.stat().st_mtime_ns + 5_000_000_000,) * 2)
        assert module.check_freshness(root, patched) == 1
        os.utime(src, ns=(old, old))
        assert module.check_freshness(root, patched) == 0

        # patch stack change -> stale fail
        p2.write_text("patch two changed\n", encoding="utf-8")
        assert module.check_freshness(root, patched) == 1
        p2.write_text("patch two\n", encoding="utf-8")
        assert module.check_freshness(root, patched) == 0

        # patched tree HEAD change -> stale fail
        (patched / "Makefile").write_text("all:\n# changed\n", encoding="utf-8")
        subprocess.run(["git", "-C", str(patched), "commit", "-qam", "changed"], check=True)
        os.utime(patched / "Makefile", ns=(old, old))
        assert module.check_freshness(root, patched) == 1
        print("PASS stale source/patch/head states rejected fail-closed")

    build_text = BUILD_SH.read_text(encoding="utf-8")
    ws_text = WORKSTATION.read_text(encoding="utf-8")
    assert "seed-vendor-cache.py" in build_text, "build.sh missing vendor cache wiring"
    assert "patched-build-freshness.py" in build_text, "build.sh missing freshness stamp write"
    assert "patched-build-freshness.py" in ws_text, "workstation builder missing freshness check"
    print("PASS build.sh and workstation builder wiring present")


def main():
    for path in (SEED, FRESH, BUILD_SH, WORKSTATION):
        assert path.is_file(), f"missing required file: {path}"
    test_vendor_cache()
    test_freshness()
    print("PASS: A2-3933 CI vendor-cache + patched freshness (5 cases)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
