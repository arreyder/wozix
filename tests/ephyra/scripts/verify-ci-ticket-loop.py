#!/usr/bin/env python3
"""A2-1140: local HOST closed-loop proof of the NUC-CI failure path.

Runs entirely on this host (0 Docker, 0 MAME, no live coordinator wake):

1. **Green control** — a real `a2-ephyra campaign` over the fixed seeds
   passes and writes **zero** failure tickets.
2. **Negative control** — `--force-failure b1c` (the slice the A2-1110/
   A2-1116 `ticket_slice.rs` proof pins) runs under its mutation control,
   shrinks the counterexample and atomically renames a valid
   `a2-ci-failure-v1` ticket into a temporary watch directory.
3. **inotify watcher** — `ci-failure-watcher.py` (the A2-1111 core with a
   bounded exit) is live on that directory in dry-run mode; it detects the
   atomic `IN_MOVED_TO`, validates the schema v1 fields, archives the
   ticket under `processed/`, logs the dry-run wake and exits 0. The proof
   asserts the inotify path was used (no polling fallback), no quarantine
   and no temp residue.
4. **Failure-step emitter** — `ci-failure-ticket.py` synthesizes a compact
   ticket and promotes a rich campaign ticket with its shrunk case, both
   atomically.
5. **No leftovers** — the real `coordination/ci-failures/` directory is
   unchanged (the loop only ever used the temp watch directory).

Usage:
    python3 -I -B tests/ephyra/scripts/verify-ci-ticket-loop.py
        [--cases 2] [--force-slice runlevel] [--keep] [--build]
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve()
EPHYRA = HERE.parent.parent            # tests/ephyra
ROOT = EPHYRA.parent.parent            # repo root
COORD = ROOT.parent / "coordination"
CI_FAILURES = COORD / "ci-failures"
WATCHER = HERE.parent / "ci-failure-watcher.py"
EMITTER = HERE.parent / "ci-failure-ticket.py"
BIN = EPHYRA / "target" / "debug" / "a2-ephyra"
SEEDS = "0xA21110,0xA21111"  # the ticket_slice.rs proven seed pair
REQUIRED_FIELDS = (
    "schema_version", "sha", "branch", "pipeline_id", "failing_step",
    "timestamp_utc", "counterexample_summary", "log_tail",
)

FAILURES = []


def fail(message):
    FAILURES.append(message)
    print("FAIL %s" % message, flush=True)


def ok(message):
    print("PASS %s" % message, flush=True)


def child_env():
    env = dict(os.environ)
    cargo_bin = Path.home() / ".cargo" / "bin"
    if cargo_bin.is_dir() and str(cargo_bin) not in env.get("PATH", ""):
        env["PATH"] = "%s:%s" % (cargo_bin, env.get("PATH", ""))
    tools = ROOT.parent / "tools"
    if "A2EMU65" not in env and shutil.which("a2emu65") is None:
        candidate = tools / "a2emu65"
        if candidate.is_file():
            env["A2EMU65"] = str(candidate)
    install = ROOT / "toolchains" / ".install"
    if "A2_CC65_BIN" not in env and (install / "cc65" / "bin").is_dir():
        env["A2_CC65_BIN"] = str(install / "cc65" / "bin")
    if ("A2_MOS_SIM" not in env
            and (install / "llvm-mos-repaired" / "bin" / "mos-sim").is_file()):
        env["A2_MOS_SIM"] = str(
            install / "llvm-mos-repaired" / "bin" / "mos-sim")
    env["A2_ROOT"] = str(ROOT)          # pin the ticket's repo_sha/sha
    env.setdefault("A2_MAKE_JOBS", "6")
    env.setdefault("CARGO_BUILD_JOBS", "6")
    return env


def limiter():
    """4 GiB address-space cap for children (lab convention)."""
    if args.no_memory_limit:
        return None
    try:
        import resource

        def _apply():
            limit = 4 << 30
            resource.setrlimit(resource.RLIMIT_AS, (limit, limit))
        return _apply
    except Exception:
        return None


def run(cmd, env, cwd=ROOT, **kw):
    return subprocess.run(cmd, cwd=str(cwd), env=env, stdin=subprocess.DEVNULL,
                          preexec_fn=limiter(), capture_output=True,
                          text=True, **kw)


def ensure_binary(env):
    if BIN.is_file() and not args.build:
        return
    cargo = shutil.which("cargo") or str(Path.home() / ".cargo" / "bin" /
                                         "cargo")
    print("building a2-ephyra (cargo %s) ..." % cargo, flush=True)
    proc = run([cargo, "build", "--offline", "--manifest-path",
                str(EPHYRA / "Cargo.toml"), "--bin", "a2-ephyra"], env)
    if proc.returncode != 0:
        fail("cargo build failed: %s" % proc.stderr[-400:])
        sys.exit(1)


def campaign(env, tmp, tag, extra, ticket_dir):
    out = tmp / ("%s-manifest.json" % tag)
    cmd = [str(BIN), "campaign", "--cases", str(args.cases),
           "--seeds", SEEDS, "--failure-ticket-dir", str(ticket_dir),
           "--out", str(out)] + extra
    start = time.monotonic()
    proc = run(cmd, env)
    return proc, out, time.monotonic() - start


def wait_for_line(path, needle, timeout):
    start = time.monotonic()
    while time.monotonic() - start < timeout:
        text = path.read_text(encoding="utf-8", errors="replace")
        if needle in text:
            return text
        time.sleep(0.05)
    return path.read_text(encoding="utf-8", errors="replace")


def load_manifest(path):
    try:
        return json.loads(Path(path).read_text(encoding="utf-8"))
    except Exception as exc:
        fail("manifest unreadable: %s: %s" % (path, exc))
        return {}


def snapshot(directory):
    if not directory.exists():
        return None
    return sorted(p.name for p in directory.iterdir())


def main():
    global args
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cases", type=int, default=2,
                        help="campaign cases per seed (default 2)")
    parser.add_argument("--force-slice", default="b1c",
                        help="slice forced into its mutation control")
    parser.add_argument("--timeout", type=float, default=300.0,
                        help="watcher timeout in seconds")
    parser.add_argument("--build", action="store_true",
                        help="rebuild a2-ephyra before running")
    parser.add_argument("--no-memory-limit", action="store_true")
    parser.add_argument("--keep", action="store_true",
                        help="keep the temp evidence directory")
    args = parser.parse_args()

    env = child_env()
    ensure_binary(env)
    if not BIN.is_file():
        fail("a2-ephyra binary missing: %s" % BIN)
        return 1

    head = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "HEAD"],
                          capture_output=True, text=True).stdout.strip()
    before = snapshot(CI_FAILURES)
    tmp = Path(tempfile.mkdtemp(prefix="a2-1140-loop-"))
    print("evidence dir: %s (repo %s, head %s)"
          % (tmp, ROOT.name, head[:12]), flush=True)

    # 1. Green control: real campaign, zero tickets.
    green_dir = tmp / "green-tickets"
    proc, manifest_path, green_secs = campaign(
        env, tmp, "green", [], green_dir)
    manifest = load_manifest(manifest_path)
    if proc.returncode != 0:
        fail("green campaign rc=%d: %s" % (proc.returncode, proc.stderr[-400:]))
    green_failed = sum(s.get("failed", 0) for s in manifest.get("slices", []))
    if green_failed:
        fail("green campaign reported %d failure(s)" % green_failed)
    tickets = sorted(green_dir.glob("*.json")) if green_dir.exists() else []
    if tickets:
        fail("green campaign wrote %d ticket(s)" % len(tickets))
    if not manifest.get("slices"):
        fail("green campaign manifest has no slices")
    if not FAILURES:
        ok("green campaign: %d slices, %d cases, 0 failures, 0 tickets "
           "(%.1fs)" % (len(manifest.get("slices", [])),
                        sum(s.get("cases_run", 0)
                            for s in manifest.get("slices", [])), green_secs))

    # 2. Negative control + live inotify watcher.
    watch = tmp / "watch"
    watch.mkdir()
    watcher_log = tmp / "watcher.log"
    log = open(watcher_log, "w", encoding="utf-8")
    watcher = subprocess.Popen(
        [sys.executable, "-I", "-B", str(WATCHER), "--watch-dir", str(watch),
         "--exit-after", "1", "--timeout", str(args.timeout)],
        cwd=str(ROOT), env=env, stdout=log, stderr=subprocess.STDOUT,
        preexec_fn=limiter())
    banner = wait_for_line(watcher_log, "watching", timeout=30.0)
    if "inotify wd=" not in banner:
        fail("watcher did not enter the inotify loop: %s"
             % banner.strip()[-300:])

    proc, forced_manifest, forced_secs = campaign(
        env, tmp, "forced", ["--force-failure", args.force_slice], watch)
    campaign_end = time.monotonic()
    if proc.returncode != 1:
        fail("forced campaign rc=%d (expected 1): %s"
             % (proc.returncode, proc.stderr[-400:]))
    if "failure-ticket" not in proc.stdout:
        fail("forced campaign printed no failure-ticket path")
    try:
        watcher_rc = watcher.wait(timeout=60.0)
    except subprocess.TimeoutExpired:
        watcher.kill()
        fail("watcher did not exit within 60s of the campaign")
        watcher_rc = -1
    detect_secs = time.monotonic() - campaign_end
    log.close()
    log_text = watcher_log.read_text(encoding="utf-8", errors="replace")

    if watcher_rc != 0:
        fail("watcher exit code %s: %s" % (watcher_rc, log_text[-300:]))
    for needle in ("inotify wd=", "processed", "dry-run wake"):
        if needle not in log_text:
            fail("watcher log missing %r: %s" % (needle, log_text[-300:]))
    if "polling" in log_text:
        fail("watcher fell back to polling (proof requires inotify)")
    if (watch / "quarantine").exists():
        fail("watcher quarantined the ticket")
    if sorted(watch.glob("*.json")):
        fail("ticket(s) left at the top of the watch dir")
    leftovers = [p.name for p in watch.glob("*") if ".tmp" in p.name]
    if leftovers:
        fail("temp residue in watch dir: %s" % leftovers)

    processed = sorted((watch / "processed").glob("*.json"))
    if len(processed) != 1:
        fail("expected exactly 1 processed ticket, got %d" % len(processed))
    ticket = {}
    if processed:
        ticket = json.loads(processed[0].read_text(encoding="utf-8"))
        for field in REQUIRED_FIELDS:
            value = ticket.get(field)
            if value is None or value == "":
                fail("ticket field missing/empty: %s" % field)
        if ticket.get("schema_version") != 1:
            fail("ticket schema_version: %r" % ticket.get("schema_version"))
        if ticket.get("schema") != "a2-ci-failure-v1":
            fail("ticket schema: %r" % ticket.get("schema"))
        if ticket.get("sha") != head:
            fail("ticket sha %r != HEAD %r" % (ticket.get("sha"), head))
        if args.force_slice not in str(ticket.get("failing_step", "")):
            fail("ticket failing_step: %r" % ticket.get("failing_step"))
        if not str(ticket.get("counterexample_summary", "")).strip():
            fail("ticket counterexample_summary empty")
        shrunk = ticket.get("shrunk_case")
        if not isinstance(shrunk, dict) or not shrunk:
            fail("ticket shrunk_case missing/empty: %r" % shrunk)
        if ticket.get("replay_identical") is not True:
            fail("ticket replay_identical: %r" % ticket.get("replay_identical"))
        if not str(ticket.get("log_tail", "")).strip():
            fail("ticket log_tail empty")
    if not FAILURES:
        ok("forced negative control: %s shrunk a counterexample, atomic "
           "ticket in %.1fs" % (args.force_slice, forced_secs))
        ok("inotify watcher: IN_MOVED_TO detected, schema v1 valid, "
           "dry-run wake, clean exit (%.1fs after campaign end)"
           % detect_secs)

    # 3. Failure-step emitter: synthesize + promote, atomically.
    synth = tmp / "synthetic"
    proc = run([sys.executable, "-I", "-B", str(EMITTER),
                "--out-dir", str(synth), "--sha", "deadbeef" * 5,
                "--branch", "test", "--pipeline-id", "42",
                "--failing-step", "tier1-abi-gates",
                "--counterexample-summary", "synthetic negative control",
                "--log-tail", "gate failed\nsee step log"], env)
    synth_files = sorted(synth.glob("*.json"))
    if proc.returncode != 0 or len(synth_files) != 1:
        fail("emitter synthesize: rc=%d files=%d"
             % (proc.returncode, len(synth_files)))
    else:
        data = json.loads(synth_files[0].read_text(encoding="utf-8"))
        if data.get("failing_step") != "tier1-abi-gates":
            fail("synthetic ticket failing_step: %r" % data.get("failing_step"))
        if data.get("sha") != "deadbeef" * 5:
            fail("synthetic ticket sha: %r" % data.get("sha"))
        for field in REQUIRED_FIELDS:
            if not data.get(field):
                fail("synthetic ticket field missing: %s" % field)

    promote_src = tmp / "campaign-tickets"
    promote_src.mkdir()
    if processed:
        shutil.copy2(processed[0], promote_src / processed[0].name)
    promoted = tmp / "promoted"
    proc = run([sys.executable, "-I", "-B", str(EMITTER),
                "--out-dir", str(promoted),
                "--campaign-dir", str(promote_src)], env)
    promoted_files = sorted(promoted.glob("*.json"))
    if proc.returncode != 0 or len(promoted_files) != 1:
        fail("emitter promote: rc=%d files=%d"
             % (proc.returncode, len(promoted_files)))
    elif processed:
        rich = json.loads(promoted_files[0].read_text(encoding="utf-8"))
        if rich.get("shrunk_case") != ticket.get("shrunk_case"):
            fail("promoted ticket lost the shrunk counterexample")
    residue = [p.name for p in list(synth.glob("*")) + list(promoted.glob("*"))
               if ".tmp" in p.name]
    if residue:
        fail("emitter temp residue: %s" % residue)
    if not FAILURES:
        ok("failure-step emitter: synthetic v1 ticket + rich campaign "
           "promotion, atomic (0 temp residue)")

    # 4. The real coordination directory never sees a file.
    after = snapshot(CI_FAILURES)
    if after != before:
        fail("coordination/ci-failures changed: %r -> %r" % (before, after))
    else:
        state = "absent" if after is None else "%d file(s) unchanged" % len(after)
        ok("coordination/ci-failures: 0 leftovers (%s)" % state)

    if args.keep:
        print("kept evidence: %s" % tmp, flush=True)
    else:
        shutil.rmtree(tmp, ignore_errors=True)

    if FAILURES:
        print("verify-ci-ticket-loop: FAIL (%d)" % len(FAILURES))
        return 1
    print("verify-ci-ticket-loop: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
