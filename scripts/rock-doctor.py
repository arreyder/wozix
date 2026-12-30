#!/usr/bin/env python3
"""rock-doctor.py -- HOST preflight + /tmp pruner for ROCK/ephyra runs (CB-03).

    rock-doctor.py [--check] [--repo DIR] [--tmp-dir DIR]
                   [--max-age-min N] [--json]
    rock-doctor.py --prune-tmp [--dry-run] [--tmp-dir DIR] [--max-age-min N]
    rock-doctor.py --self-test

--check (default) reports, without changing anything:
  tmp_space    free space on the tmp dir (warn under 2 GiB) and
               CCACHE_DIR writability (fail when set but unwritable)
  ulimit_v     RLIMIT_AS: ok when unlimited, warn when capped (the lab
               convention caps build parallelism instead of relying on
               an address-space cap; a cap here can OOM cargo builds)
  repo         with --repo: `git rev-parse HEAD` resolves (fail) and
               worktree dirtiness (warn with entry count)
  stale_tmp    a2-ephyra-* dirs older than --max-age-min (warn)

--prune-tmp safely removes ONLY directories named a2-ephyra-* under the
tmp dir whose mtime is older than --max-age-min (default 20); --dry-run
lists instead of removing. Newer dirs, non-matching paths, plain files,
and symlinks are never touched.

Exit: 0 ok (warnings allowed), 1 a check failed, 2 invalid arguments.
"""
import argparse
import json
import os
import resource
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

MIN_FREE_BYTES = 2 * 1024 * 1024 * 1024
PREFIX = "a2-ephyra-"


def _check(name, status, detail):
    return {"name": name, "status": status, "detail": detail}


def check_tmp_space(tmp_dir, ccache_dir):
    checks = []
    try:
        usage = shutil.disk_usage(tmp_dir)
    except OSError as e:
        checks.append(_check("tmp_space", "fail", f"{tmp_dir}: {e.strerror or e}"))
    else:
        if usage.free < MIN_FREE_BYTES:
            checks.append(_check(
                "tmp_space", "warn",
                f"{tmp_dir}: only {usage.free // (1024 * 1024)} MiB free "
                f"(< 2 GiB; a2-ephyra-* scratch can ENOSPC mid-run)"))
        else:
            checks.append(_check(
                "tmp_space", "ok",
                f"{tmp_dir}: {usage.free // (1024 * 1024)} MiB free"))
        if not os.access(tmp_dir, os.W_OK):
            checks.append(_check("tmp_space", "fail",
                                 f"{tmp_dir}: not writable"))
    ccache = ccache_dir or os.path.expanduser("~/.cache/ccache")
    if os.path.isdir(ccache):
        writable = os.access(ccache, os.W_OK)
        checks.append(_check(
            "ccache_dir", "ok" if writable else "fail",
            f"{ccache}: {'writable' if writable else 'NOT writable'}"))
    elif ccache_dir:
        parent = os.path.dirname(os.path.abspath(ccache)) or "."
        writable = os.access(parent, os.W_OK)
        checks.append(_check(
            "ccache_dir", "ok" if writable else "fail",
            f"{ccache}: does not exist yet; parent {parent} "
            f"{'writable (will be created)' if writable else 'NOT writable'}"))
    else:
        checks.append(_check("ccache_dir", "ok",
                               f"{ccache}: not present; ccache unused"))
    return checks


def check_ulimit_v():
    soft, _hard = resource.getrlimit(resource.RLIMIT_AS)
    if soft == resource.RLIM_INFINITY:
        return _check("ulimit_v", "ok", "RLIMIT_AS unlimited")
    return _check(
        "ulimit_v", "warn",
        f"RLIMIT_AS capped at {soft} bytes; cargo builds can OOM under an "
        "address-space cap (lab convention: cap parallelism, not VM)")


def check_repo(repo):
    def git(*args):
        return subprocess.run(["git", "-C", str(repo), *args],
                              capture_output=True, text=True, timeout=30)
    r = git("rev-parse", "HEAD")
    if r.returncode != 0:
        return [_check("repo", "fail",
                       f"{repo}: git rev-parse HEAD failed: "
                       f"{r.stderr.strip()[:120]}")]
    head = r.stdout.strip()
    checks = [_check("repo", "ok", f"{repo}: HEAD {head[:12]}")]
    r = git("status", "--porcelain")
    if r.returncode != 0:
        checks.append(_check("repo", "warn",
                             f"{repo}: git status failed: "
                             f"{r.stderr.strip()[:120]}"))
    else:
        dirty = [ln for ln in r.stdout.splitlines() if ln.strip()]
        if dirty:
            checks.append(_check(
                "repo", "warn",
                f"{repo}: worktree dirty ({len(dirty)} entr"
                f"{'y' if len(dirty) == 1 else 'ies'}); first: {dirty[0][:80]}"))
        else:
            checks.append(_check("repo", "ok", f"{repo}: worktree clean"))
    return checks


def stale_dirs(tmp_dir, max_age_min, now=None):
    """Names of a2-ephyra-* directories in tmp_dir older than the cutoff."""
    now = time.time() if now is None else now
    cutoff = now - max_age_min * 60
    out = []
    try:
        entries = sorted(Path(tmp_dir).iterdir())
    except OSError:
        return out
    for p in entries:
        if not p.name.startswith(PREFIX):
            continue
        if p.is_symlink() or not p.is_dir():
            continue
        try:
            if p.stat().st_mtime < cutoff:
                out.append(p.name)
        except OSError:
            continue
    return out


def check_stale(tmp_dir, max_age_min):
    stale = stale_dirs(tmp_dir, max_age_min)
    if stale:
        shown = ", ".join(stale[:5])
        if len(stale) > 5:
            shown += f", … (+{len(stale) - 5} more)"
        return _check("stale_tmp", "warn",
                      f"{len(stale)} {PREFIX}* dir(s) older than "
                      f"{max_age_min} min in {tmp_dir}: {shown} "
                      "(--prune-tmp removes them)")
    return _check("stale_tmp", "ok",
                  f"no {PREFIX}* dirs older than {max_age_min} min in {tmp_dir}")


def prune_tmp(tmp_dir, max_age_min, dry_run):
    removed, errors = [], []
    for name in stale_dirs(tmp_dir, max_age_min):
        path = Path(tmp_dir) / name
        if dry_run:
            removed.append(name)
            continue
        # Re-verify at removal time: still a real matching directory.
        if path.is_symlink() or not path.is_dir() \
                or not path.name.startswith(PREFIX):
            errors.append(f"{name}: skipped (no longer a plain {PREFIX}* dir)")
            continue
        try:
            shutil.rmtree(path)
            removed.append(name)
        except OSError as e:
            errors.append(f"{name}: {e.strerror or e}")
    return removed, errors


def self_test():
    ok = True

    def check(label, cond, detail=""):
        nonlocal ok
        print("  self-test %s: %s %s" % (label, "PASS" if cond else "FAIL", detail))
        ok = ok and cond

    exe = [sys.executable, os.path.abspath(__file__)]
    with tempfile.TemporaryDirectory(prefix="rock-doctor-test-") as td:
        td = Path(td)
        old = td / "a2-ephyra-old-1234"
        fresh = td / "a2-ephyra-fresh-5678"
        unrelated = td / "other-old-9999"
        afile = td / "a2-ephyra-old-file"
        for d in (old, fresh, unrelated):
            d.mkdir()
            (d / "payload").write_text("x")
        afile.write_text("not a dir")
        now = time.time()
        for p in (old, unrelated, afile):
            os.utime(p, (now - 3600, now - 3600))     # 60 min old
        # Dry-run first: lists the old dir, removes nothing.
        r = subprocess.run(exe + ["--prune-tmp", "--dry-run", "--tmp-dir", str(td),
                                  "--max-age-min", "20"],
                           capture_output=True, text=True)
        check("dry-run preserves old dirs",
              r.returncode == 0 and old.is_dir() and fresh.is_dir()
              and "a2-ephyra-old-1234" in r.stdout, r.stderr.strip()[:80])
        # Real prune: old a2-ephyra dir gone; fresh, unrelated, file kept.
        r = subprocess.run(exe + ["--prune-tmp", "--tmp-dir", str(td),
                                  "--max-age-min", "20", "--json"],
                           capture_output=True, text=True)
        payload = json.loads(r.stdout) if r.returncode == 0 else {}
        check("prune removes only stale a2-ephyra-* dirs",
              r.returncode == 0 and not old.exists() and fresh.is_dir()
              and unrelated.is_dir() and afile.is_file()
              and payload.get("pruned") == ["a2-ephyra-old-1234"],
              r.stderr.strip()[:80])
        # --check JSON shape + stale check now clean. Pin CCACHE_DIR
        # inside the temp dir so a read-only HOME cannot fail the run.
        env = dict(os.environ, CCACHE_DIR=str(td / "ccache"))
        r = subprocess.run(exe + ["--check", "--tmp-dir", str(td), "--json"],
                           capture_output=True, text=True, env=env)
        payload = json.loads(r.stdout) if r.returncode == 0 else {}
        names = {c["name"]: c["status"] for c in payload.get("checks", [])}
        check("--check JSON shape, stale_tmp ok after prune",
              r.returncode == 0 and names.get("stale_tmp") == "ok"
              and "tmp_space" in names and "ulimit_v" in names,
              r.stderr.strip()[:80])
        # Invalid args exit 2.
        r = subprocess.run(exe + ["--prune-tmp", "--tmp-dir", str(td),
                                  "--max-age-min", "-1"],
                           capture_output=True, text=True)
        check("negative --max-age-min refused (rc=2)", r.returncode == 2,
              f"rc={r.returncode}")
        r = subprocess.run(exe + ["--check", "--repo", str(td / "no-such-repo")],
                           capture_output=True, text=True)
        check("--repo on non-repo fails (rc=1)",
              r.returncode == 1 and "rev-parse" in r.stdout + r.stderr)
    print("rock-doctor: SELF-TEST %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true",
                    help="run preflight checks (default)")
    ap.add_argument("--prune-tmp", action="store_true",
                    help=f"remove stale {PREFIX}* dirs from the tmp dir")
    ap.add_argument("--dry-run", action="store_true",
                    help="with --prune-tmp: list only, remove nothing")
    ap.add_argument("--max-age-min", type=int, default=20,
                    help="stale threshold in minutes (default 20)")
    ap.add_argument("--tmp-dir", type=Path, default=Path("/tmp"),
                    help="tmp directory to inspect/prune (default /tmp)")
    ap.add_argument("--repo", type=Path, default=None,
                    help="with --check: also verify this git worktree")
    ap.add_argument("--json", action="store_true", help="emit JSON only")
    ap.add_argument("--self-test", action="store_true",
                    help="run the temp-dir controls and exit")
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    if args.max_age_min < 0:
        ap.error("--max-age-min must be >= 0")
    if args.prune_tmp:
        removed, errors = prune_tmp(args.tmp_dir, args.max_age_min,
                                      args.dry_run)
        for e in errors:
            print(f"rock-doctor: prune error: {e}", file=sys.stderr)
        if args.json:
            sys.stdout.write(json.dumps(
                {"pruned": removed, "dry_run": args.dry_run,
                 "errors": errors}, sort_keys=True) + "\n")
        else:
            verb = "would prune" if args.dry_run else "pruned"
            for name in removed:
                print(f"  {verb}: {name}")
            print(f"rock-doctor: {len(removed)} dir(s) "
                  f"{'would be ' if args.dry_run else ''}pruned from "
                  f"{args.tmp_dir} (older than {args.max_age_min} min)")
        return 1 if errors else 0
    checks = []
    checks.extend(check_tmp_space(args.tmp_dir, os.environ.get("CCACHE_DIR")))
    checks.append(check_ulimit_v())
    if args.repo:
        checks.extend(check_repo(args.repo))
    checks.append(check_stale(args.tmp_dir, args.max_age_min))
    failed = [c for c in checks if c["status"] == "fail"]
    warned = [c for c in checks if c["status"] == "warn"]
    if args.json:
        sys.stdout.write(json.dumps(
            {"checks": checks, "ok": not failed}, sort_keys=True) + "\n")
    else:
        for c in checks:
            print(f"  [{c['status']}] {c['name']}: {c['detail']}")
        print(f"rock-doctor: {'FAIL' if failed else 'PASS'} "
              f"({len(checks)} checks, {len(warned)} warning(s))")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
