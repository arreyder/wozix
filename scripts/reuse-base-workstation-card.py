#!/usr/bin/env python3
"""Copy an exact-ancestor archived workstation card after verifying its digest."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import tempfile

CARD_BYTES = 16_777_216


def regular_open(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    if not stat.S_ISREG(os.fstat(fd).st_mode):
        os.close(fd)
        raise ValueError("not a regular file")
    return os.fdopen(fd, "rb")


def reuse(base_ref, head, archive, dest, repo=None):
    if dest.resolve().is_relative_to(archive.resolve()):
        return False
    try:
        base = subprocess.check_output(
            ["git", "rev-parse", "--verify", base_ref + "^{commit}"],
            cwd=repo, text=True, stderr=subprocess.DEVNULL).strip()
        if not re.fullmatch("[0-9a-f]{40}", base):
            return False
        if subprocess.run(["git", "merge-base", "--is-ancestor", base, head],
                          cwd=repo, stderr=subprocess.DEVNULL).returncode:
            return False
    except (OSError, subprocess.CalledProcessError):
        return False
    records = [archive / "latest-green.json",
               archive / "qual" / base / "provenance.json"]
    records.extend(sorted(archive.glob(f"main-p*-{base[:8]}.json"), reverse=True))
    for record in records:
        try:
            if any(p.is_symlink() for p in (record, *record.parents)):
                continue
            with regular_open(record) as stream:
                doc = json.load(stream)
            pins = [doc[k] for k in ("sha", "git_sha", "commit") if k in doc]
            digest = doc.get("sha256")
            if not pins or any(pin != base for pin in pins):
                continue
            if not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest):
                continue
            if doc.get("bytes", CARD_BYTES) != CARD_BYTES:
                continue
            name = ("latest-green.hdv" if record.name == "latest-green.json"
                    else "maux-direct-workstation.hdv" if record.name == "provenance.json"
                    else record.with_suffix(".hdv").name)
            image = record.parent / name
            # Hash the exact bytes copied, and publish the destination atomically.
            with regular_open(image) as src:
                if os.fstat(src.fileno()).st_size != CARD_BYTES:
                    continue
                dest.parent.mkdir(parents=True, exist_ok=True)
                with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as tmp:
                    scratch = Path(tmp.name)
                    try:
                        data = src.read(CARD_BYTES + 1)
                        if len(data) != CARD_BYTES or hashlib.sha256(data).hexdigest() != digest:
                            continue
                        tmp.write(data)
                        tmp.close()
                        os.replace(scratch, dest)
                        print(f"base workstation card: HIT {base} {digest} {CARD_BYTES} bytes ({image})")
                        return True
                    finally:
                        scratch.unlink(missing_ok=True)
        except (OSError, ValueError, TypeError, AttributeError):
            continue
    return False


def self_test():
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        repo = root / "repo"
        repo.mkdir()
        def git(*args):
            return subprocess.check_output(["git", "-C", str(repo), *args], text=True).strip()
        git("init", "-q", "-b", "main")
        git("-c", "user.name=test", "-c", "user.email=test@test", "commit", "-qm", "base", "--allow-empty")
        base = git("rev-parse", "HEAD")
        archive = root / "archive"
        archive.mkdir()
        image = archive / "latest-green.hdv"
        data = bytes(CARD_BYTES)
        image.write_bytes(data)
        doc = {"sha": base, "sha256": hashlib.sha256(data).hexdigest(), "bytes": CARD_BYTES}
        record = archive / "latest-green.json"
        dest = root / "dest.hdv"
        def check(want, **changes):
            record.write_text(json.dumps(doc | changes))
            dest.unlink(missing_ok=True)
            assert reuse(base, "HEAD", archive, dest, repo) == want
            assert dest.exists() == want
        check(True)
        check(False, sha="0" * 40)
        check(False, sha256="0" * 64)
        image.write_bytes(b"short")
        check(False)
        image.unlink()
        other = root / "other.hdv"
        other.write_bytes(data)
        image.symlink_to(other)
        check(False)
        image.unlink()
        image.write_bytes(data)
        check(True)
        git("checkout", "-q", "--orphan", "other")
        git("-c", "user.name=test", "-c", "user.email=test@test", "commit", "-qm", "other", "--allow-empty")
        assert not reuse(base, "HEAD", archive, dest, repo)
    print("reuse-base-workstation-card self-test: PASS")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--base-ref")
    parser.add_argument("--head", default="HEAD")
    parser.add_argument("--archive-dir", type=Path)
    parser.add_argument("--dest", type=Path)
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return 0
    if not all((args.base_ref, args.archive_dir, args.dest)):
        parser.error("--base-ref, --archive-dir and --dest are required")
    if reuse(args.base_ref, args.head, args.archive_dir, args.dest):
        return 0
    print("base workstation card: MISS (local build required)")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
