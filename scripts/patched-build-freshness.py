#!/usr/bin/env python3
"""Stamp and verify third_party/src/maux-patched build freshness (A2-3933).

`os/maux/build.sh patched` writes a stamp after a successful patched build.
`scripts/build-direct-workstation-image.sh` checks the stamp before reading
`third_party/src/maux-patched/build/*.bin`, so a seeded or stale patched tree
cannot silently ship binaries built from an older source/patch stack.

The stamp binds the build to:
  * the base MAUX_COMMIT from os/maux/build.sh,
  * the exact `third_party/patches/maux/*.patch` stack (names + sha256),
  * the patched worktree HEAD commit.
The check is O(number of patches + tracked source files) and never builds;
an already-fresh tree passes in milliseconds.
"""
from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from datetime import datetime, timezone

SCHEMA = 1
STAMP_REL = Path("build/.a2-patched-stamp")
PLAY_REL = Path("build/play.po")


def _expected_base_commit(root: Path) -> str:
    build_sh = root / "os" / "maux" / "build.sh"
    text = build_sh.read_text(encoding="utf-8")
    match = re.search(r"^MAUX_COMMIT=([0-9a-f]{40})\b", text, re.M)
    if not match:
        raise ValueError(f"MAUX_COMMIT not found in {build_sh}")
    return match.group(1)


def patch_stack_digest(root: Path) -> tuple[str, int]:
    patch_dir = root / "third_party" / "patches" / "maux"
    patches = sorted(patch_dir.glob("*.patch"), key=lambda p: p.name)
    if not patches:
        raise ValueError(f"no patches under {patch_dir}")
    digest = hashlib.sha256()
    for patch in patches:
        digest.update(patch.name.encode("utf-8"))
        digest.update(b"\0")
        digest.update(hashlib.sha256(patch.read_bytes()).digest())
    return digest.hexdigest(), len(patches)


def _git_head(patched: Path) -> str:
    result = subprocess.run(
        ["git", "-C", str(patched), "rev-parse", "HEAD"],
        capture_output=True, text=True, check=False,
    )
    if result.returncode != 0:
        raise ValueError(
            f"cannot read git HEAD of {patched}: {result.stderr.strip() or 'git failed'}"
        )
    return result.stdout.strip()


def _read_stamp(stamp: Path) -> dict[str, str]:
    fields: dict[str, str] = {}
    for line in stamp.read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        key, sep, value = line.partition("=")
        if not sep:
            raise ValueError(f"malformed stamp line: {line!r}")
        fields[key.strip()] = value.strip()
    return fields


def write_stamp(root: Path, patched: Path, base_commit: str | None = None) -> int:
    root = Path(root)
    patched = Path(patched)
    play = patched / PLAY_REL
    if not play.is_file():
        print(f"patched-build-freshness: missing {play}; cannot stamp incomplete build", file=sys.stderr)
        return 1
    try:
        base = base_commit or _expected_base_commit(root)
        patch_sha, patch_count = patch_stack_digest(root)
        head = _git_head(patched)
    except (OSError, ValueError) as exc:
        print(f"patched-build-freshness: cannot write stamp: {exc}", file=sys.stderr)
        return 1

    stamp = patched / STAMP_REL
    stamp.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        f"schema={SCHEMA}",
        f"base_commit={base}",
        f"patch_stack_sha256={patch_sha}",
        f"patch_count={patch_count}",
        f"patched_head={head}",
        f"built_utc={datetime.now(timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')}",
    ]
    temporary = None
    try:
        fd, temporary = tempfile.mkstemp(prefix=".patched-stamp.", dir=stamp.parent)
        with open(fd, "w", encoding="utf-8") as output:
            output.write("\n".join(lines) + "\n")
        temporary_path = Path(temporary)
        temporary = None
        temporary_path.replace(stamp)
    finally:
        if temporary is not None:
            try:
                Path(temporary).unlink()
            except OSError:
                pass
    print(
        f"patched-build-freshness: stamped {patched} "
        f"(patches={patch_count} sha256={patch_sha[:12]} head={head[:12]})"
    )
    return 0


def check_freshness(root: Path, patched: Path, base_commit: str | None = None) -> int:
    root = Path(root)
    patched = Path(patched)
    stamp = patched / STAMP_REL
    if not stamp.is_file():
        print(
            f"patched-build-freshness: STALE {patched}: missing {STAMP_REL}; "
            "run os/maux/build.sh patched first",
            file=sys.stderr,
        )
        return 1
    try:
        fields = _read_stamp(stamp)
        if fields.get("schema") != str(SCHEMA):
            raise ValueError(f"unsupported stamp schema {fields.get('schema')!r}")
        expected_base = base_commit or _expected_base_commit(root)
        if fields.get("base_commit") != expected_base:
            raise ValueError(
                f"stamp base_commit {fields.get('base_commit')} != {expected_base}"
            )
        patch_sha, patch_count = patch_stack_digest(root)
        if fields.get("patch_stack_sha256") != patch_sha:
            raise ValueError(
                "patch stack changed: stamp "
                f"{fields.get('patch_stack_sha256')} != current {patch_sha}"
            )
        if fields.get("patch_count") != str(patch_count):
            raise ValueError(
                f"patch count changed: stamp {fields.get('patch_count')} != {patch_count}"
            )
        head = _git_head(patched)
        if fields.get("patched_head") != head:
            raise ValueError(
                f"patched tree HEAD changed: stamp {fields.get('patched_head')} != {head}"
            )
        play = patched / PLAY_REL
        if not play.is_file():
            raise ValueError(f"missing build output {play}")
        play_mtime = play.stat().st_mtime_ns
        newer = []
        inputs = [patched / "Makefile", patched / "src", patched / "inc"]
        for item in inputs:
            if item.is_file():
                if item.stat().st_mtime_ns > play_mtime:
                    newer.append(item)
            elif item.is_dir():
                for path in item.rglob("*"):
                    if path.is_file() and path.stat().st_mtime_ns > play_mtime:
                        newer.append(path)
                        break
            if newer:
                break
        if newer:
            rel = newer[0].relative_to(patched)
            raise ValueError(f"source newer than build/play.po: {rel}")
    except (OSError, ValueError) as exc:
        print(
            f"patched-build-freshness: STALE {patched}: {exc}; "
            "run os/maux/build.sh patched first",
            file=sys.stderr,
        )
        return 1
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, type=Path, help="apple2-lab checkout root")
    parser.add_argument("--patched", required=True, type=Path,
                        help="third_party/src/maux-patched tree")
    parser.add_argument("--base-commit", default=None,
                        help="override MAUX_COMMIT parsed from os/maux/build.sh")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--write-stamp", action="store_true",
                      help="write the freshness stamp after a successful build")
    mode.add_argument("--check", action="store_true", help="verify freshness (default)")
    args = parser.parse_args(argv)
    if args.write_stamp:
        return write_stamp(args.root, args.patched, args.base_commit)
    return check_freshness(args.root, args.patched, args.base_commit)


if __name__ == "__main__":
    raise SystemExit(main())
