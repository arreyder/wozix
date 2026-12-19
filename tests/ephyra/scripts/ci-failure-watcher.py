#!/usr/bin/env python3
"""Bounded, zero-poll inotify watcher for NUC-CI failure tickets (A2-1140).

This is the A2-1111 ``scripts/ci-failure-watcher.py`` core reduced to what
the local closed-loop proof (``verify-ci-ticket-loop.py``) needs: validate
the A2-1111 schema v1 fields, archive a valid ticket under ``processed/``
(or quarantine a malformed one with a ``.err`` sidecar), log the dry-run
wake (no live coordinator wake), and exit cleanly.

Deliberate differences from the canonical watcher, all test-oriented:

* ``--exit-after N`` and ``--timeout SECONDS`` bound a run so a proof can
  assert a clean exit instead of SIGTERMing a daemon.
* live mode requires Linux ``inotify`` (no polling fallback): the proof
  asserts the ``IN_MOVED_TO`` path, not a directory scan. Exit 3 if
  inotify is unavailable.
* no dedup seed and no ``--wake-cmd``; the wake is always the dry-run log.

The canonical watcher stays authoritative for the coordinator; the
``tests/ticket_slice.rs`` suite continues to drive it end to end (``--once``).

Usage:
    ci-failure-watcher.py --watch-dir DIR [--exit-after N] [--timeout S]
    ci-failure-watcher.py --watch-dir DIR --once
"""
import argparse
import ctypes
import json
import os
import select
import struct
import sys
import time
from pathlib import Path

IN_MOVED_TO = 0x00000080
IN_CLOSE_WRITE = 0x00000008

REQUIRED_FIELDS = (
    "schema_version", "sha", "branch", "pipeline_id", "failing_step",
    "timestamp_utc", "counterexample_summary", "log_tail",
)


def validate_ticket(data):
    """Return a list of schema errors ([] means valid)."""
    if not isinstance(data, dict):
        return ["ticket is not a JSON object"]
    errors = []
    for field in REQUIRED_FIELDS:
        if field not in data:
            errors.append("missing field: %s" % field)
        elif data[field] is None or data[field] == "":
            errors.append("empty field: %s" % field)
    if errors:
        return errors
    if str(data["schema_version"]) != "1":
        errors.append("unsupported schema_version: %r"
                      % (data["schema_version"],))
    return errors


def unique_dest(directory, name):
    directory.mkdir(parents=True, exist_ok=True)
    dest = directory / name
    if not dest.exists():
        return dest
    stem = name[:-5] if name.endswith(".json") else name
    counter = 1
    while True:
        counter += 1
        dest = directory / ("%s.%d.json" % (stem, counter))
        if not dest.exists():
            return dest


class Watcher:
    def __init__(self, watch_dir):
        self.watch_dir = Path(watch_dir)
        self.processed = self.watch_dir / "processed"
        self.quarantine = self.watch_dir / "quarantine"

    def process_file(self, path):
        """Process one ticket file; returns a status string."""
        path = Path(path)
        try:
            ticket = json.loads(path.read_text(encoding="utf-8"))
        except Exception as exc:  # malformed JSON (incl. partial writes)
            return self._quarantine(path, "invalid JSON: %s" % exc)
        errors = validate_ticket(ticket)
        if errors:
            return self._quarantine(path, "; ".join(errors))
        dest = unique_dest(self.processed, path.name)
        os.rename(path, dest)
        print("ci-failure-watcher: dry-run wake for %s step=%s sha=%s"
              % (dest, ticket.get("failing_step"), ticket.get("sha")),
              flush=True)
        return "processed"

    def _quarantine(self, path, reason):
        dest = unique_dest(self.quarantine, path.name)
        os.rename(path, dest)
        dest.with_suffix(dest.suffix + ".err").write_text(
            reason + "\n", encoding="utf-8")
        print("ci-failure-watcher: quarantined %s: %s" % (dest, reason),
              flush=True)
        return "quarantined"

    def scan_once(self):
        self.watch_dir.mkdir(parents=True, exist_ok=True)
        results = []
        for path in sorted(self.watch_dir.glob("*.json")):
            if path.is_file():
                results.append((path, self.process_file(path)))
        return results

    def watch(self, exit_after=None, timeout=None):
        """Live inotify loop; returns the process exit code."""
        self.watch_dir.mkdir(parents=True, exist_ok=True)
        handled = sum(
            1 for _, status in self.scan_once()
            if status in ("processed", "quarantined"))
        fd = _inotify_init()
        if fd is None:
            print("ci-failure-watcher: inotify unavailable (live mode "
                  "requires Linux inotify)", flush=True)
            return 3
        wd = _inotify_add_watch(fd, self.watch_dir)
        if wd < 0:
            os.close(fd)
            print("ci-failure-watcher: inotify_add_watch failed for %s"
                  % self.watch_dir, flush=True)
            return 3
        print("ci-failure-watcher: watching %s (inotify wd=%d)"
              % (self.watch_dir, wd), flush=True)
        deadline = time.monotonic() + timeout if timeout else None
        while True:
            if exit_after is not None and handled >= exit_after:
                return 0
            wait = 1.0
            if deadline is not None:
                wait = max(0.0, deadline - time.monotonic())
                if wait == 0.0:
                    print("ci-failure-watcher: timeout after %ss with "
                          "%d ticket(s) handled" % (timeout, handled),
                          flush=True)
                    return 4
            readable, _, _ = select.select([fd], [], [], wait)
            if not readable:
                continue
            data = os.read(fd, 65536)
            offset = 0
            while offset + 16 <= len(data):
                _wd, mask, _cookie, length = struct.unpack_from(
                    "iIII", data, offset)
                offset += 16
                name = data[offset:offset + length].split(b"\0", 1)[0]
                offset += length
                if mask & (IN_MOVED_TO | IN_CLOSE_WRITE) and name:
                    path = self.watch_dir / name.decode(
                        "utf-8", "surrogateescape")
                    if path.suffix == ".json" and path.is_file():
                        status = self.process_file(path)
                        if status in ("processed", "quarantined"):
                            handled += 1


_LIBC = None


def _libc():
    global _LIBC
    if _LIBC is None:
        _LIBC = ctypes.CDLL("libc.so.6", use_errno=True)
        _LIBC.inotify_init1.restype = ctypes.c_int
        _LIBC.inotify_init1.argtypes = [ctypes.c_int]
        _LIBC.inotify_init.restype = ctypes.c_int
        _LIBC.inotify_add_watch.restype = ctypes.c_int
        _LIBC.inotify_add_watch.argtypes = [
            ctypes.c_int, ctypes.c_char_p, ctypes.c_uint32]
    return _LIBC


def _inotify_init():
    try:
        libc = _libc()
        fd = libc.inotify_init1(0o4000)  # IN_NONBLOCK
        if fd < 0:
            fd = libc.inotify_init()
        return fd if fd >= 0 else None
    except Exception:
        return None


def _inotify_add_watch(fd, path):
    mask = IN_MOVED_TO | IN_CLOSE_WRITE
    return _libc().inotify_add_watch(
        fd, str(path).encode("utf-8", "surrogateescape"), mask)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--watch-dir", default="coordination/ci-failures")
    p.add_argument("--exit-after", type=int, default=None,
                   help="exit 0 once N tickets have been handled")
    p.add_argument("--timeout", type=float, default=None,
                   help="exit 4 when no ticket arrives within S seconds")
    p.add_argument("--once", action="store_true",
                   help="scan once, process any tickets, and exit")
    args = p.parse_args(argv)
    watcher = Watcher(args.watch_dir)
    if args.once:
        for _path, status in watcher.scan_once():
            print(status)
        return 0
    return watcher.watch(exit_after=args.exit_after, timeout=args.timeout)


if __name__ == "__main__":
    sys.exit(main())
