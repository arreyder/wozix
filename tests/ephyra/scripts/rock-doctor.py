#!/usr/bin/env python3
"""rock-doctor -- fast preflight for the ROCK (tests/ephyra) HOST suite.

A2-1436 / HF-05 + CB-03.  Answers, in under a second and without building
anything or touching the guest:

  * are the host prerequisites on PATH (cargo, rustc, gcc, git)?
  * is this a usable git worktree (pin_tree's git-object fallback)?
  * are the A2_*_TREE overrides / sibling trees / probe paths reachable?
  * is the DUT build dir, ccache dir and address-space limit usable?
  * which /tmp/wozix-ephyra-* entries are stale, and (--prune-tmp) remove them.

Exit status is 0 when no FAIL was reported, 1 otherwise.  `--self-test`
exercises pass / fail / --dry-run / --prune-tmp on isolated temp dirs only,
never touching the real /tmp/wozix-ephyra-* entries or any worktree.
"""

from __future__ import annotations

import argparse
import os
import re
import resource
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

DEFAULT_MAX_AGE_MIN = 20
MIN_TMP_FREE_BYTES = 2 * 1024**3  # run-campaign.sh refuses to start below this

_RE_ENV = re.compile(r"A2_[A-Z0-9_]*_TREE")
_RE_SIBLING = re.compile(r'join\("(a2-\d{4})"\)')
_RE_REL = re.compile(r'rel:\s*"([^"]+)"')
_RE_CONST = re.compile(r'const\s+[A-Z0-9_]+\s*:\s*&str\s*=\s*"([^"]+)"')
_RE_HEX = re.compile(r"[0-9a-f]{32,64}")

_LEVELS = ("FAIL", "WARN", "REFUSE", "PRUNE", "DRY-RUN", "PASS", "INFO")


class Cfg:
    """Everything run_checks() needs, injectable for the self-test."""

    def __init__(self, root, crate, tmp_root, env, which, max_age_min, prune, dry_run):
        self.root = Path(root)
        self.crate = Path(crate)
        self.tmp_root = Path(tmp_root)
        self.env = env
        self.which = which
        self.max_age_min = max_age_min
        self.prune = prune
        self.dry_run = dry_run


def _run(cmd, timeout=20):
    try:
        return subprocess.run(
            cmd, capture_output=True, text=True, timeout=timeout, check=False
        )
    except (OSError, subprocess.SubprocessError):
        return None


def _tool_version(path, tool):
    out = _run([path, "--version"], timeout=10)
    if out is None or out.returncode != 0:
        return None
    return out.stdout.splitlines()[0].strip() if out.stdout.strip() else None


def _git_out(root, *args, timeout=20):
    out = _run(["git", "-C", str(root), *args], timeout=timeout)
    if out is None or out.returncode != 0:
        return None
    return out.stdout.strip()


def _git_lines(root, *args, timeout=30):
    out = _run(["git", "-C", str(root), *args], timeout=timeout)
    if out is None or out.returncode != 0:
        return None
    return out.stdout.splitlines()


def _is_probe_path(rel):
    """Filter the string literals down to pin_tree() probe files."""
    if " " in rel or "{" in rel or rel.startswith("/") or rel.startswith("build/"):
        return False
    if "/" not in rel or _RE_HEX.fullmatch(rel):
        return False
    return True


def discover(crate):
    """Scan crate sources for A2_*_TREE names, sibling joins and probe paths."""
    envs, siblings, probes = set(), set(), set()
    src = Path(crate) / "src"
    if not src.is_dir():
        return envs, siblings, probes
    for path in sorted(src.rglob("*.rs")):
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        envs.update(_RE_ENV.findall(text))
        siblings.update(_RE_SIBLING.findall(text))
        probes.update(_RE_REL.findall(text))
        for value in _RE_CONST.findall(text):
            if _is_probe_path(value):
                probes.add(value)
    return envs, siblings, probes


def _writable_dir(p):
    p = Path(p)
    if p.is_dir():
        return os.access(p, os.W_OK)
    if p.exists():
        return False
    parent = p.parent
    while not parent.exists() and parent != parent.parent:
        parent = parent.parent
    return os.access(parent, os.W_OK)


def scan_tmp(tmp_root, max_age_min):
    """Return (stale, refused): stale = [(path, age_min)], refused = [(path, why)]."""
    stale, refused = [], []
    root = Path(tmp_root)
    try:
        root_real = os.path.realpath(root)
        scan = list(os.scandir(root))
    except OSError:
        return stale, refused
    now = time.time()
    for entry in sorted(scan, key=lambda e: e.name):
        if not entry.name.startswith("a2-ephyra-"):
            continue
        path = Path(entry.path)
        try:
            if entry.is_symlink():
                # Never follow a2-ephyra-* symlinks out of the tmp root.
                refused.append((path, "symlink, refusing to follow"))
                continue
            if not entry.is_dir(follow_symlinks=False):
                refused.append((path, "not a directory"))
                continue
            if os.path.dirname(os.path.realpath(entry.path)) != root_real:
                refused.append((path, "resolves outside the tmp root"))
                continue
            age = (now - entry.stat(follow_symlinks=False).st_mtime) / 60.0
            if age >= max_age_min:
                stale.append((path, age))
        except OSError as exc:
            refused.append((path, f"stat failed: {exc}"))
    return stale, refused


def _fmt_bytes(n):
    return f"{n / 1024**3:.1f} GiB"


def run_checks(cfg):
    """Run every preflight check; return [(level, name, detail), ...]."""
    rows = []

    def add(level, name, detail):
        rows.append((level, name, detail))

    root = Path(cfg.root)
    crate = Path(cfg.crate)

    # ---- host prerequisites -------------------------------------------
    for tool, hint in (
        ("cargo", " (add $HOME/.cargo/bin to PATH)"),
        ("rustc", " (add $HOME/.cargo/bin to PATH)"),
        ("gcc", ""),
        ("git", ""),
    ):
        path = cfg.which(tool)
        if not path:
            add("FAIL", f"host-{tool}", f"{tool} not on PATH{hint}")
            continue
        version = _tool_version(path, tool)
        add("PASS", f"host-{tool}", f"{path}" + (f" -- {version}" if version else ""))

    if not root.is_dir():
        add("FAIL", "root", f"{root} is not a directory")
    else:
        add("PASS", "root", str(root))
    if cfg.env.get("A2_ROOT"):
        ar = Path(cfg.env["A2_ROOT"])
        if ar.is_dir():
            add("PASS", "env:A2_ROOT", str(ar))
        else:
            add("FAIL", "env:A2_ROOT", f"{ar} is not a directory (unset A2_ROOT)")

    # ---- git worktree + object reachability ---------------------------
    if _git_out(root, "rev-parse", "--is-inside-work-tree") != "true":
        add(
            "FAIL",
            "repo",
            f"{root} is not a git worktree (slice drivers and the pin_tree git-object "
            "fallback need one; run from a worktree of apple2-lab)",
        )
    else:
        head = _git_out(root, "rev-parse", "--short", "HEAD") or "?"
        branch = _git_out(root, "rev-parse", "--abbrev-ref", "HEAD") or "?"
        add("PASS", "repo", f"git worktree, HEAD {head} on {branch}")

    # ---- discovered trees / probe paths -------------------------------
    envs, siblings, probes = discover(crate)
    if not (crate / "src").is_dir():
        add("FAIL", "crate", f"{crate / 'src'} not found (expected tests/ephyra/src)")

    set_vars = sorted(n for n in envs if n in cfg.env)
    if not set_vars:
        add(
            "PASS",
            "env",
            "no A2_*_TREE overrides set (sibling worktrees and git objects are used)",
        )
    for name in set_vars:
        target = Path(str(cfg.env[name]))
        if target.is_dir():
            add("PASS", f"env:{name}", str(target))
        else:
            add(
                "FAIL",
                f"env:{name}",
                f"{target} is not a directory (unset {name} or point it at the "
                "pinned tree)",
            )

    # ---- DUT build dir -------------------------------------------------
    dut_env = cfg.env.get("A2_DUT_BUILD_DIR")
    if dut_env:
        p = Path(dut_env)
        add(
            "PASS" if p.is_dir() else "FAIL",
            "build:A2_DUT_BUILD_DIR",
            str(p) if p.is_dir() else f"{p} is not a directory",
        )
    else:
        hits = [
            p
            for p in (root.parent / "a2-1114" / "build/direct", root / "build/direct")
            if p.is_dir()
        ]
        if hits:
            add("PASS", "build", f"DUT artifacts present at {hits[0]}")
        else:
            add(
                "WARN",
                "build",
                "no build/direct (set A2_DUT_BUILD_DIR or build the DUT image "
                "first: scripts/build-direct-*.sh)",
            )

    # ---- ccache --------------------------------------------------------
    ccache_dir = cfg.env.get("CCACHE_DIR")
    if ccache_dir:
        if _writable_dir(ccache_dir):
            add("PASS", "ccache", f"CCACHE_DIR={ccache_dir} writable")
        else:
            add(
                "FAIL",
                "ccache",
                f"CCACHE_DIR={ccache_dir} is not writable (a read-only ccache fails "
                "every gcc-built slice; unset CCACHE_DIR or fix its permissions)",
            )
    elif cfg.which("ccache"):
        base = Path(cfg.env.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "ccache"
        if _writable_dir(base):
            add("PASS", "ccache", f"{base} writable (or creatable)")
        else:
            add(
                "WARN",
                "ccache",
                f"{base} not writable (run-campaign.sh sets CCACHE_DISABLE=1, but "
                "direct gcc-based slices may fail)",
            )

    # ---- address-space limit ------------------------------------------
    try:
        soft, _hard = resource.getrlimit(resource.RLIMIT_AS)
    except (AttributeError, ValueError):
        soft = resource.RLIM_INFINITY
    if soft == resource.RLIM_INFINITY:
        add("PASS", "rlimit", "address space unlimited (uncapped build allowed)")
    else:
        add(
            "WARN",
            "rlimit",
            f"RLIMIT_AS={_fmt_bytes(soft)}: fine for tests, but run the one-time "
            "uncapped `cargo build --offline --bin a2-ephyra` first (a capped "
            "re-link dies: Cannot allocate memory (os error 12))",
        )

    # ---- sibling worktrees + git fallback -----------------------------
    present = sorted(s for s in siblings if (root.parent / s).is_dir())
    missing = sorted(s for s in siblings if s not in present)
    if siblings:
        detail = f"{len(present)}/{len(siblings)} sibling worktrees present"
        if missing:
            shown = ", ".join(missing[:8]) + (" ..." if len(missing) > 8 else "")
            detail += f"; missing fall back to git objects: {shown}"
        add("INFO", "siblings", detail)

    scan = _git_lines(root, "log", "--all", "--format=", "--name-only")
    if scan is None:
        add("WARN", "fallback", "git history scan failed (cannot prove pin_tree fallback)")
    else:
        historic = {line.strip() for line in scan if line.strip()}
        unreachable = sorted(p for p in probes if p not in historic)
        if unreachable:
            shown = ", ".join(unreachable[:8]) + (" ..." if len(unreachable) > 8 else "")
            add(
                "WARN",
                "fallback",
                f"{len(unreachable)}/{len(probes)} probe paths not reachable in git "
                f"history: {shown}; pin_tree will fail for these (set A2_*_TREE or "
                "fetch the missing ref)",
            )
        else:
            add("PASS", "fallback", f"{len(probes)} probe paths reachable in git history")

    # ---- tmp lifecycle -------------------------------------------------
    tmp_root = Path(cfg.tmp_root)
    pin_dirs = sorted(tmp_root.glob("a2-ephyra-pin-*")) if tmp_root.is_dir() else []
    if pin_dirs:
        add(
            "INFO",
            "pin-cache",
            f"{len(pin_dirs)} a2-ephyra-pin-* trees in {tmp_root} (rebuildable, "
            "safe to delete)",
        )

    try:
        free = shutil.disk_usage(tmp_root).free
    except OSError:
        add("WARN", "tmp-space", f"cannot stat {tmp_root}")
    else:
        add(
            "FAIL" if free < MIN_TMP_FREE_BYTES else "PASS",
            "tmp-space",
            f"{tmp_root}: {_fmt_bytes(free)} free (campaign needs "
            f"{_fmt_bytes(MIN_TMP_FREE_BYTES)})",
        )

    stale, refused = scan_tmp(tmp_root, cfg.max_age_min)
    for path, why in refused:
        add("REFUSE", "tmp", f"{path}: {why} (not touched)")
    if stale:
        add(
            "WARN",
            "tmp",
            f"{len(stale)} stale a2-ephyra-* entries older than "
            f"{cfg.max_age_min:g}m in {tmp_root} (run with --prune-tmp)",
        )
    else:
        add(
            "PASS",
            "tmp",
            f"no a2-ephyra-* entries older than {cfg.max_age_min:g}m in {tmp_root}",
        )

    if cfg.prune:
        for path, age in stale:
            if cfg.dry_run:
                add("DRY-RUN", "prune", f"would remove {path} ({age:.0f}m)")
            else:
                try:
                    shutil.rmtree(path)
                    add("PRUNE", "prune", f"removed {path} ({age:.0f}m)")
                except OSError as exc:
                    add("FAIL", "prune", f"{path}: {exc}")

    return rows


def print_report(rows, cfg):
    for level, name, detail in rows:
        print(f"{level:<7} {name}: {detail}")
    failed = sum(1 for l, _, _ in rows if l == "FAIL")
    warned = sum(1 for l, _, _ in rows if l == "WARN")
    refused = sum(1 for l, _, _ in rows if l == "REFUSE")
    state = "FAILED" if failed else "OK"
    print(
        f"rock-doctor: {state} -- {len(rows)} checks, {failed} failed, {warned} warnings, "
        f"{refused} refused (root={cfg.root}, tmp-root={cfg.tmp_root}, "
        f"max-age={cfg.max_age_min:g}m, prune={'dry-run' if cfg.dry_run else 'yes' if cfg.prune else 'no'})"
    )
    return failed


# ---------------------------------------------------------------------------
# self-test
# ---------------------------------------------------------------------------


def _selftest():
    failures = 0

    def check(name, ok, detail=""):
        nonlocal failures
        if not ok:
            failures += 1
        print(f"SELFTEST {'PASS' if ok else 'FAIL'} {name}" + (f"  [{detail}]" if detail else ""))

    sandbox = Path(tempfile.mkdtemp(prefix="a2-rock-doctor-selftest-"))
    try:
        repo = sandbox / "repo"
        (repo / "tests/ephyra/src").mkdir(parents=True)
        (repo / "sdk").mkdir()
        (repo / "sdk/fake.c").write_text("/* fake probe */\n")
        (repo / "tests/ephyra/src/mod_fake.rs").write_text(
            'const REL_FAKE: &str = "sdk/fake.c";\n'
            'const ARTIFACT: &str = "build/direct/fake.o";\n'
            "fn f() {\n"
            '    let _ = std::env::var("A2_FAKE_TREE");\n'
            '    let _ = parent.join("a2-9999");\n'
            "}\n"
        )
        _run(["git", "init", "-q", str(repo)])
        _run(["git", "-C", str(repo), "add", "-A"])
        _run(
            [
                "git",
                "-C",
                str(repo),
                "-c",
                "user.email=selftest@wozix.invalid",
                "-c",
                "user.name=selftest",
                "commit",
                "-qm",
                "selftest",
            ]
        )
        (repo / "build/direct").mkdir(parents=True)
        tmp_root = sandbox / "tmp"
        tmp_root.mkdir()

        base = dict(
            root=repo,
            crate=repo / "tests/ephyra",
            tmp_root=tmp_root,
            env={},
            which=lambda t: f"/nonexistent/{t}",
            max_age_min=20,
            prune=False,
            dry_run=False,
        )

        # 1. pass: everything resolves, no FAIL/WARN from required checks.
        rows = run_checks(Cfg(**base))
        fails = [f"{n}: {d}" for l, n, d in rows if l == "FAIL"]
        check("pass scenario has no FAIL", not fails, "; ".join(fails))
        check(
            "pass scenario resolves the fake probe",
            any(l == "PASS" and n == "fallback" and "1 probe path" in d for l, n, d in rows),
        )
        check(
            "pass scenario reports no env overrides",
            any(l == "PASS" and n == "env" and "no A2_*_TREE overrides" in d for l, n, d in rows),
        )
        check(
            "pass scenario accepts the git worktree",
            any(l == "PASS" and n == "repo" for l, n, d in rows),
        )

        # 2. fail: A2_FAKE_TREE points at a missing directory.
        env_bad = dict(base, env={"A2_FAKE_TREE": str(sandbox / "missing-tree")})
        rows = run_checks(Cfg(**env_bad))
        check(
            "missing A2_*_TREE override is a FAIL",
            any(l == "FAIL" and n == "env:A2_FAKE_TREE" for l, n, d in rows),
        )

        # 3. fail: root is not a git worktree.
        nogit = sandbox / "nogit"
        nogit.mkdir()
        rows = run_checks(Cfg(**dict(base, root=nogit)))
        check(
            "non-git root is a FAIL",
            any(l == "FAIL" and n == "repo" for l, n, d in rows),
        )

        # 4. --dry-run + --prune-tmp: stale dir listed, nothing deleted.
        stale = tmp_root / "a2-ephyra-stale"
        fresh = tmp_root / "a2-ephyra-fresh"
        other = tmp_root / "not-a2-dir"
        stale.mkdir()
        fresh.mkdir()
        other.mkdir()
        old = time.time() - 40 * 60
        os.utime(stale, (old, old))
        rows = run_checks(Cfg(**dict(base, prune=True, dry_run=True)))
        check(
            "dry-run reports the stale entry",
            any(l == "DRY-RUN" and n == "prune" and "a2-ephyra-stale" in d for l, n, d in rows),
        )
        check("dry-run kept the stale entry", stale.is_dir())
        check("dry-run kept the fresh entry", fresh.is_dir())

        # 5. --prune-tmp: stale removed, fresh + unrelated entries kept.
        rows = run_checks(Cfg(**dict(base, prune=True, dry_run=False)))
        check(
            "prune removed the stale entry",
            any(l == "PRUNE" and n == "prune" and "a2-ephyra-stale" in d for l, n, d in rows),
        )
        check("prune deleted the stale dir", not stale.exists())
        check("prune kept the fresh dir", fresh.is_dir())
        check("prune kept the unrelated dir", other.is_dir())

        # 6. escape symlink: refused, target outside the tmp root untouched.
        outside = sandbox / "outside"
        outside.mkdir()
        (outside / "keep.txt").write_text("keep\n")
        link = tmp_root / "a2-ephyra-escape"
        link.symlink_to(outside)
        rows = run_checks(Cfg(**dict(base, prune=True, dry_run=False)))
        check(
            "escape symlink is refused",
            any(l == "REFUSE" and n == "tmp" and "a2-ephyra-escape" in d for l, n, d in rows),
        )
        check("escape target untouched", (outside / "keep.txt").is_file())
        check("escape symlink untouched", link.is_symlink())
    finally:
        shutil.rmtree(sandbox, ignore_errors=True)

    print(f"rock-doctor --self-test: {'PASS' if not failures else 'FAIL'} ({failures} failures)")
    return failures


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def main(argv=None):
    # scripts -> ephyra -> tests -> worktree root
    default_root = Path(__file__).resolve().parents[3]
    ap = argparse.ArgumentParser(
        prog="rock-doctor.py",
        description="Fast preflight for the ROCK (tests/ephyra) HOST suite.",
    )
    ap.add_argument("--root", default=str(default_root), help="worktree root (default: repo of this script)")
    ap.add_argument("--crate", default=None, help="ephyra crate dir (default: <root>/tests/ephyra)")
    ap.add_argument(
        "--tmp-root",
        default=os.environ.get("TMPDIR") or tempfile.gettempdir(),
        help="tmp dir the campaign uses (default: $TMPDIR or /tmp)",
    )
    ap.add_argument("--max-age-min", type=float, default=DEFAULT_MAX_AGE_MIN,
                    help=f"stale age for /tmp pruning (default: {DEFAULT_MAX_AGE_MIN})")
    ap.add_argument("--prune-tmp", action="store_true",
                    help="remove stale a2-ephyra-* entries under --tmp-root")
    ap.add_argument("--dry-run", action="store_true",
                    help="with --prune-tmp: report what would be removed")
    ap.add_argument("--self-test", action="store_true",
                    help="run the deterministic self-test on isolated temp dirs")
    args = ap.parse_args(argv)

    if args.self_test:
        return 1 if _selftest() else 0
    if args.dry_run and not args.prune_tmp:
        ap.error("--dry-run is only meaningful together with --prune-tmp")

    cfg = Cfg(
        root=args.root,
        crate=args.crate or Path(args.root) / "tests/ephyra",
        tmp_root=args.tmp_root,
        env=os.environ,
        which=shutil.which,
        max_age_min=args.max_age_min,
        prune=args.prune_tmp,
        dry_run=args.dry_run,
    )
    rows = run_checks(cfg)
    return 1 if print_report(rows, cfg) else 0


if __name__ == "__main__":
    sys.exit(main())
