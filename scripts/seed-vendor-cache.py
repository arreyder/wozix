#!/usr/bin/env python3
"""Seed locked maux vendor artifacts from an offline runner cache (gh#47).

`os/maux/build.sh` calls this immediately before `make vendor-prodos
vendor-merlin` in the patched tree.  The cache (`A2_VENDOR_CACHE`, default
`/cache/vendor`) may contain the locked files either by basename
(`$cache/VALIDATE.PO`, `$cache/ProDOS_2_4.dsk`, ... ) or under their lock
relative path (`$cache/vendor/ProDOS_2_4.dsk`).

Rules:
  * Every cached file is checked against its `dependencies.lock.json`
    sha256 (and byte count when recorded) before it is copied.
  * A matching cached file is installed atomically only when the destination
    under `<maux-tree>/vendor/` is absent or hash-mismatched.
  * A wrong-hash cache file is rejected fail-closed and never copied; the
    caller may still fall back to the upstream vendor fetch.
  * A missing cache directory is a quiet no-op (upstream fetch fallback).
  * No network access is performed here.

Exit status: 0 when the cache is absent or every present file is valid (and
seeded/skipped), 1 when a present cache entry was rejected or a copy failed.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile

SCHEMA = 1


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _artifact_entries(node, prefix: str = ""):
    """Yield (label, entry) for every locked artifact carrying path+sha256."""
    if isinstance(node, dict):
        path = node.get("path")
        sha = node.get("sha256")
        if isinstance(path, str) and isinstance(sha, str):
            yield prefix or path, node
            return
        for key in sorted(node):
            child_prefix = f"{prefix}.{key}" if prefix else str(key)
            yield from _artifact_entries(node[key], child_prefix)
    elif isinstance(node, list):
        for idx, item in enumerate(node):
            yield from _artifact_entries(item, f"{prefix}[{idx}]")


def _cache_candidates(cache: Path, rel_path: str):
    rel = Path(rel_path)
    if rel.is_absolute() or ".." in rel.parts:
        raise ValueError(f"unsafe lock artifact path: {rel_path!r}")
    candidates = [cache / rel.name]
    if len(rel.parts) > 1:
        candidates.append(cache / rel)
    seen = set()
    for candidate in candidates:
        if candidate not in seen:
            seen.add(candidate)
            yield candidate


def _valid_file(path: Path, expected_sha: str, expected_bytes):
    if not path.is_file():
        return False
    try:
        if expected_bytes is not None and path.stat().st_size != expected_bytes:
            return False
        return _sha256_file(path) == expected_sha
    except OSError:
        return False


def seed_vendor_cache(maux_tree: Path, cache: Path, out=None, err=None) -> int:
    """Copy verified locked artifacts from cache into maux_tree/vendor."""
    out = out if out is not None else sys.stdout
    err = err if err is not None else sys.stderr
    maux_tree = Path(maux_tree)
    cache = Path(cache)

    if not cache.is_dir():
        print(f"[vendor-cache] cache directory absent: {cache} (upstream fetch)", file=out)
        return 0

    lock_path = maux_tree / "dependencies.lock.json"
    if not lock_path.is_file():
        print(f"[vendor-cache] no dependencies.lock.json in {maux_tree}; skipping", file=err)
        return 0
    try:
        lock = json.loads(lock_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        print(f"[vendor-cache] cannot read {lock_path}: {exc}", file=err)
        return 1

    entries = list(_artifact_entries(lock.get("artifacts", {})))
    rejected = 0
    for label, entry in entries:
        rel_path = entry["path"]
        expected_sha = entry["sha256"].lower()
        expected_bytes = entry.get("bytes")
        if expected_bytes is not None and not isinstance(expected_bytes, int):
            print(f"[vendor-cache] bad byte count for {label} in lock", file=err)
            rejected += 1
            continue
        try:
            dest = maux_tree / Path(rel_path)
        except (TypeError, ValueError) as exc:
            print(f"[vendor-cache] invalid artifact path for {label}: {exc}", file=err)
            rejected += 1
            continue

        if _valid_file(dest, expected_sha, expected_bytes):
            continue

        cached = None
        try:
            for candidate in _cache_candidates(cache, rel_path):
                if candidate.is_file():
                    cached = candidate
                    break
        except ValueError as exc:
            print(f"[vendor-cache] REJECTED {label}: {exc}", file=err)
            rejected += 1
            continue

        if cached is None:
            print(f"[vendor-cache] no cached {rel_path} in {cache}; upstream fetch", file=out)
            continue

        try:
            actual_bytes = cached.stat().st_size
            actual_sha = _sha256_file(cached)
        except OSError as exc:
            print(f"[vendor-cache] REJECTED {rel_path} ({cached}): unreadable: {exc}", file=err)
            rejected += 1
            continue
        if (expected_bytes is not None and actual_bytes != expected_bytes) or actual_sha != expected_sha:
            print(
                f"[vendor-cache] REJECTED {rel_path} ({cached}): "
                f"sha256 {actual_sha} ({actual_bytes} bytes) != locked "
                f"{expected_sha} ({expected_bytes} bytes); not copying",
                file=err,
            )
            rejected += 1
            continue

        temporary = None
        try:
            dest.parent.mkdir(parents=True, exist_ok=True)
            fd, temporary = tempfile.mkstemp(prefix=".vendor-cache.", dir=dest.parent)
            with os.fdopen(fd, "wb") as output, cached.open("rb") as source:
                shutil.copyfileobj(source, output, length=1 << 20)
                output.flush()
                os.fsync(output.fileno())
            os.chmod(temporary, 0o644)
            copied_sha = _sha256_file(Path(temporary))
            copied_bytes = Path(temporary).stat().st_size
            if copied_sha != expected_sha or (
                expected_bytes is not None and copied_bytes != expected_bytes
            ):
                raise OSError(
                    f"copied sha256 {copied_sha} ({copied_bytes} bytes) != locked "
                    f"{expected_sha} ({expected_bytes} bytes)"
                )
            os.replace(temporary, dest)
            temporary = None
            print(
                f"[vendor-cache] seeded {rel_path} from {cached} "
                f"(sha256 {expected_sha}, {actual_bytes} bytes)",
                file=out,
            )
        except OSError as exc:
            print(f"[vendor-cache] FAILED to seed {rel_path}: {exc}", file=err)
            rejected += 1
        finally:
            if temporary is not None:
                try:
                    os.unlink(temporary)
                except OSError:
                    pass

    return 1 if rejected else 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--maux-tree", required=True, type=Path,
                        help="maux source/worktree containing dependencies.lock.json and vendor/")
    parser.add_argument("--cache", type=Path,
                        default=Path(os.environ.get("A2_VENDOR_CACHE", "/cache/vendor")),
                        help="offline vendor cache directory (default: $A2_VENDOR_CACHE or /cache/vendor)")
    args = parser.parse_args(argv)
    return seed_vendor_cache(args.maux_tree, args.cache)


if __name__ == "__main__":
    raise SystemExit(main())
