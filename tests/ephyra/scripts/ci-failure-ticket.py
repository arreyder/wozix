#!/usr/bin/env python3
"""Atomically emit the ci ``status: [failure]`` ticket (A2-1140).

Runs in the root ``.ci.yml`` failure step. The ticket is the
A2-1111 ``ci-failure-ticket`` schema v1 (``schema_version`` 1, ``sha``,
``branch``, ``pipeline_id``, ``failing_step``, ``timestamp_utc``,
``counterexample_summary``, ``log_tail``) so the zero-poll inotify watcher
accepts it without quarantine.

Two modes:

* **Promote** (``--campaign-dir``): if the Tier-3 campaign left
  ``a2-ci-failure-v1`` tickets there, copy each one atomically into the
  output directory. Those carry the shrunk counterexample, the failing
  slice, the seed and the 2x replay flag, so the ticket the watcher sees
  is the rich one.
* **Synthesize** (no campaign tickets): build a compact v1 ticket from
  ``--failing-step`` / ``--counterexample-summary`` / ``--log-tail``
  (defaults from the ci ``CI_*`` environment, then from git) so a
  Tier-1 gate failure still wakes the coordinator.

Every write is temp file + ``fsync`` + ``rename`` in the destination
directory, so an ``IN_MOVED_TO`` watcher never sees a partial document.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

SCHEMA_VERSION = 1
REQUIRED_FIELDS = (
    "schema_version", "sha", "branch", "pipeline_id", "failing_step",
    "timestamp_utc", "counterexample_summary", "log_tail",
)


def _atomic_write(dest, text):
    dest = Path(dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(
        prefix="." + dest.name + ".tmp.", dir=str(dest.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as fh:
            fh.write(text)
            fh.flush()
            os.fsync(fh.fileno())
        os.rename(tmp, dest)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise
    return dest


def _unique(directory, name):
    dest = Path(directory) / name
    stem = name[:-5] if name.endswith(".json") else name
    counter = 1
    while dest.exists():
        counter += 1
        dest = Path(directory) / ("%s.%d.json" % (stem, counter))
    return dest


def _valid_ticket(data):
    if not isinstance(data, dict):
        return False
    for field in REQUIRED_FIELDS:
        value = data.get(field)
        if value is None or value == "":
            return False
    return str(data.get("schema_version")) == "1"


def promote_campaign_tickets(campaign_dir, out_dir):
    """Copy valid campaign tickets atomically; returns the paths written."""
    written = []
    campaign_dir = Path(campaign_dir)
    if not campaign_dir.is_dir():
        return written
    for path in sorted(campaign_dir.glob("*.json")):
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except Exception:
            continue
        if not _valid_ticket(data):
            continue
        dest = _unique(out_dir, path.name)
        _atomic_write(dest, path.read_text(encoding="utf-8"))
        written.append(dest)
    return written


def _git(*args):
    try:
        out = subprocess.run(["git", *args], capture_output=True, text=True,
                             check=True)
        return out.stdout.strip()
    except Exception:
        return ""


def build_ticket(args):
    sha = args.sha or os.environ.get("CI_COMMIT_SHA") or _git(
        "rev-parse", "HEAD") or "unknown"
    branch = args.branch or os.environ.get("CI_BRANCH") or _git(
        "rev-parse", "--abbrev-ref", "HEAD") or "unknown"
    pipeline = (args.pipeline_id or os.environ.get("CI_PIPELINE_NUMBER")
                or "unknown")
    step = (args.failing_step or os.environ.get("CI_STEP_NAME")
            or "unknown")
    return {
        "schema_version": SCHEMA_VERSION,
        "sha": sha,
        "branch": branch,
        "pipeline_id": str(pipeline),
        "failing_step": step,
        "timestamp_utc": datetime.now(timezone.utc).strftime(
            "%Y-%m-%dT%H:%M:%SZ"),
        "counterexample_summary": args.counterexample_summary,
        "log_tail": args.log_tail,
    }


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out-dir", default="coordination/ci-failures")
    p.add_argument("--campaign-dir", default="",
                   help="directory with a2-ci-failure-v1 tickets to promote")
    p.add_argument("--sha", default="")
    p.add_argument("--branch", default="")
    p.add_argument("--pipeline-id", default="")
    p.add_argument("--failing-step", default="")
    p.add_argument("--counterexample-summary", default="pipeline step failed")
    p.add_argument("--log-tail", default="")
    p.add_argument("--log-tail-lines", type=int, default=50)
    args = p.parse_args(argv)

    if args.campaign_dir:
        written = promote_campaign_tickets(args.campaign_dir, args.out_dir)
        if written:
            for path in written:
                print(path)
            return 0

    if not args.log_tail and not sys.stdin.isatty():
        lines = sys.stdin.read().splitlines()
        args.log_tail = "\n".join(lines[-args.log_tail_lines:])
    ticket = build_ticket(args)
    name = "%s-%s-%s.json" % (
        _slug(ticket["pipeline_id"]), _slug(ticket["sha"][:12]),
        _slug(ticket["failing_step"]))
    dest = _unique(args.out_dir, name)
    _atomic_write(dest, json.dumps(ticket, indent=2, sort_keys=True) + "\n")
    print(dest)
    return 0


def _slug(text):
    return "".join(c if c.isalnum() or c in "-_" else "-"
                   for c in str(text))[:64] or "unknown"


if __name__ == "__main__":
    sys.exit(main())
