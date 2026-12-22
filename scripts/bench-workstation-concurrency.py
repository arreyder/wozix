#!/usr/bin/env python3
"""A2-2977 host-driven 0/1/2/4-user concurrency & tail-latency harness.

This is a HOST benchmark/orchestration and parser tool.  It changes no guest,
kernel, syscall, ABI, or card bytes and needs no MAME boot or Docker container.

Modes
-----
``--mock`` (default)
    Deterministic offline self-test.  Generates a closed trace document for
    0/1/2/4 interactive users x cold/warm cache states and runs it through
    the same parser/scorer used for real traces.  It reads no clock, socket,
    thread, subprocess, or filesystem and emits byte-identical JSON.

``--trace FILE``
    Parse and score an external emulator/benchmark trace document
    (``a2-workstation-concurrency-trace-v1``).  Prompt-to-prompt samples are
    derived ONLY from external host monotonic nanosecond timestamps
    (``host_monotonic_ns``) supplied by the orchestrator; guest cycle counts
    or guest-reported latency are not accepted as prompt timings.  CPU data
    is either an ``iotop -b`` transcript, cumulative SYS_KSTAT snapshots, or
    a host-process CPU interval record.  Validated trace provenance
    (``a2-trace-provenance-v1``) is emitted as ``report["provenance"]``
    (null otherwise); those fields are self-declared by the trace
    producer and are not checked against a card file or git.

``--live``
    Bounded real HOST driver (0/1/2/4 users x warm only — ``cold`` is
    rejected fail-closed, see ``run_live`` LIVE-01; loopback telnet TCP,
    PTY serial/local consoles, loopback HTTP, and a repo-local filesystem
    fixture).  Prompt-to-prompt timings are measured by the external host
    with ``time.monotonic_ns()``.  CPU has a separate boot-inclusive
    cumulative value and an interval delta.  Fixture scratch lives under
    ``build/bench-workstation-concurrency/`` (never /tmp), is removed on
    exit, and no serial device, MAME, Docker, or external network is used.

Required measurement shape
--------------------------
* user matrix: exactly 0, 1, 2, 4 interactive users;
* cache state: explicit cold and warm runs, never pooled together;
* workloads: idle telnet, idle serial, concurrent typing, HTTP GET, FS
  traversal; idle telnet/serial and HTTP/FS exist even in the 0-user run;
* per-user external-host prompt-to-prompt p50/p95/p99 plus overall typing
  stats, bytes/s, and failure counts;
* fairness across active typing users (p50/p99 spread + Jain sample/latency
  indices) with a fail-closed verdict;
* interval CPU counters strictly separated from boot-inclusive cumulative
  numbers.  The first ``iotop -b`` row (or first cumulative snapshot) is
  tagged ``scope=boot_inclusive`` and marked
  ``included_in_interval_metrics=false``; interval metrics come only from
  row 1+ / snapshot deltas and are tagged ``scope=interval`` with
  ``excludes_boot_inclusive=true``.

Exit codes: 0 PASS, 1 valid measurement with failures/fairness regressions,
2 usage or malformed/incomplete trace error.
"""
from __future__ import annotations

import argparse
import http.client
import http.server
import json
import math
import os
import pty
import re
import resource
import select
import shutil
import socket
import sys
import threading
import time
import tty
from pathlib import Path

SCHEMA = "a2-workstation-concurrency-bench-v1"
TRACE_SCHEMA = "a2-workstation-concurrency-trace-v1"
PROVENANCE_SCHEMA = "a2-trace-provenance-v1"
USERS = (0, 1, 2, 4)
CACHE_STATES = ("cold", "warm")
WORKLOADS = ("idle_telnet", "idle_serial", "typing", "http", "fs")
ALLOWED_TRANSPORTS = ("telnet", "serial", "local_vc")
CPU_HZ = 60
FAIRNESS_MAX_RATIO = 4.0
MAX_JSON_BYTES = 4 * 1024 * 1024
MAX_JSON_DEPTH = 24
MAX_SEQ_INT = (1 << 63) - 1

ROOT = Path(__file__).resolve().parent.parent
SCRATCH_PARENT = ROOT / "build" / "bench-workstation-concurrency"
LIVE_DELAY_S = 0.002
IDLE_PROBE_LINE = b"idle-probe"
IDLE_PROBE_TIMEOUT_S = 2.0

# CLI option bounds for --live (fail closed on unreasonable requests).
LIVE_MAX_OPS = 50
LIVE_MAX_HTTP = 50
LIVE_MAX_FS = 20


class BenchError(ValueError):
    """Invalid usage, malformed trace, or incomplete evidence (exit 2)."""


# ---------------------------------------------------------------------------
# Small, strict validation / arithmetic helpers
# ---------------------------------------------------------------------------

def _is_seq_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def _req_int(v, what, *, minimum=0, maximum=MAX_SEQ_INT):
    if not _is_seq_int(v):
        raise BenchError("%s must be an integer" % what)
    if v < minimum or v > maximum:
        raise BenchError("%s out of range [%d, %d]: %r" %
                         (what, minimum, maximum, v))
    return v


def _req_bool(v, what):
    if not isinstance(v, bool):
        raise BenchError("%s must be a boolean" % what)
    return v


def _req_str(v, what, allowed=None):
    if not isinstance(v, str) or not v:
        raise BenchError("%s must be a non-empty string" % what)
    if allowed is not None and v not in allowed:
        raise BenchError("%s must be one of %s, got %r" %
                         (what, ", ".join(allowed), v))
    return v


def _req_dict(v, what):
    if not isinstance(v, dict):
        raise BenchError("%s must be a JSON object" % what)
    return v


def _req_list(v, what):
    if not isinstance(v, list):
        raise BenchError("%s must be a JSON array" % what)
    return v


def _check_keys(obj, required, optional, what):
    """Reject missing and unknown keys (closed schema)."""
    _req_dict(obj, what)
    req = set(required)
    allowed = req | set(optional)
    keys = set(obj)
    missing = req - keys
    unknown = keys - allowed
    if missing:
        raise BenchError("%s missing key(s): %s" %
                         (what, ", ".join(sorted(missing))))
    if unknown:
        raise BenchError("%s unknown key(s): %s" %
                         (what, ", ".join(sorted(unknown))))
    return obj


def _ratio6(numer, denom, what="ratio"):
    if denom <= 0:
        raise BenchError("%s denominator must be positive" % what)
    return round(numer / denom, 6)


def _ns_to_s(ns):
    return round(ns / 1_000_000_000, 6)


def _round6(v, what):
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise BenchError("%s must be numeric" % what)
    if not math.isfinite(v) or v < 0:
        raise BenchError("%s must be finite and >= 0" % what)
    return round(float(v), 6)


def _percentile_rank(ordered, pct):
    """Nearest-rank percentile over already sorted non-empty samples."""
    if not ordered:
        raise BenchError("percentile of empty sample list")
    if isinstance(pct, bool) or not isinstance(pct, int) or not 1 <= pct <= 100:
        raise BenchError("percentile must be an integer in 1..100")
    rank = (pct * len(ordered) + 99) // 100
    return ordered[max(1, rank) - 1]


def percentile(values, pct):
    """Nearest-rank percentile of an unsorted list of numbers."""
    if not values:
        raise BenchError("percentile of empty sample list")
    vals = []
    for v in values:
        if isinstance(v, bool) or not isinstance(v, (int, float)):
            raise BenchError("percentile sample must be numeric")
        if not math.isfinite(v):
            raise BenchError("percentile sample must be finite")
        vals.append(v)
    return _percentile_rank(sorted(vals), pct)


def _stats_from_ns(durations_ns):
    """p50/p95/p99/max/mean in seconds from positive integer-ns samples."""
    if not durations_ns:
        raise BenchError("latency summary needs at least one sample")
    ordered = sorted(durations_ns)
    for d in ordered:
        if not _is_seq_int(d) or d <= 0:
            raise BenchError("latency sample must be a positive integer ns")
    total = sum(ordered)
    return {
        "n": len(ordered),
        "p50_s": _ns_to_s(_percentile_rank(ordered, 50)),
        "p95_s": _ns_to_s(_percentile_rank(ordered, 95)),
        "p99_s": _ns_to_s(_percentile_rank(ordered, 99)),
        "max_s": _ns_to_s(ordered[-1]),
        "mean_s": round(total / (len(ordered) * 1_000_000_000), 6),
    }


def _empty_stats():
    return {
        "n": 0,
        "p50_s": None,
        "p95_s": None,
        "p99_s": None,
        "max_s": None,
        "mean_s": None,
    }


def _parse_user_selection(text):
    if not isinstance(text, str) or not text.strip():
        raise BenchError("--users must be a non-empty comma list")
    seen = []
    for item in text.split(","):
        item = item.strip()
        if not item:
            raise BenchError("empty user count in --users")
        if not re.fullmatch(r"\d+", item):
            raise BenchError("user count must be a whole number: %r" % item)
        n = int(item)
        if n not in USERS:
            raise BenchError("user count must be one of 0,1,2,4; got %d" % n)
        if n in seen:
            raise BenchError("duplicate user count: %d" % n)
        seen.append(n)
    return tuple(sorted(seen))


def _parse_cache_selection(text):
    if not isinstance(text, str) or not text.strip():
        raise BenchError("--cache-states must be a non-empty comma list")
    seen = []
    for item in text.split(","):
        item = item.strip()
        if item not in CACHE_STATES:
            raise BenchError("cache state must be cold or warm; got %r" % item)
        if item in seen:
            raise BenchError("duplicate cache state: %r" % item)
        seen.append(item)
    return tuple(s for s in CACHE_STATES if s in seen)


# ---------------------------------------------------------------------------
# Strict bounded JSON loading (duplicate keys, NaN/Inf, depth, size)
# ---------------------------------------------------------------------------

def _no_duplicates(pairs):
    out = {}
    for k, v in pairs:
        if k in out:
            raise BenchError("duplicate JSON key: %r" % k)
        out[k] = v
    return out


def _bad_constant(s):
    raise BenchError("non-finite JSON constant not allowed: %s" % s)


def _check_depth(v, depth=0):
    if depth > MAX_JSON_DEPTH:
        raise BenchError("JSON nesting exceeds %d levels" % MAX_JSON_DEPTH)
    if isinstance(v, dict):
        for k, val in v.items():
            if not isinstance(k, str):
                raise BenchError("JSON object key must be string")
            _check_depth(val, depth + 1)
    elif isinstance(v, list):
        for val in v:
            _check_depth(val, depth + 1)


def strict_json_loads(text):
    if not isinstance(text, str):
        raise BenchError("trace JSON must be text")
    try:
        doc = json.loads(text, object_pairs_hook=_no_duplicates,
                         parse_constant=_bad_constant)
    except BenchError:
        raise
    except (ValueError, TypeError, RecursionError) as exc:
        raise BenchError("malformed trace JSON: %s" % exc)
    _check_depth(doc)
    return doc


def load_trace_file(path):
    try:
        st = os.stat(path)
    except OSError as exc:
        raise BenchError("cannot stat trace %s: %s" % (path, exc))
    if st.st_size > MAX_JSON_BYTES:
        raise BenchError("trace exceeds %d bytes: %s" % (MAX_JSON_BYTES, path))
    try:
        with open(path, "rb") as f:
            raw = f.read(MAX_JSON_BYTES + 1)
    except OSError as exc:
        raise BenchError("cannot read trace %s: %s" % (path, exc))
    if len(raw) > MAX_JSON_BYTES:
        raise BenchError("trace exceeds %d bytes: %s" % (MAX_JSON_BYTES, path))
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise BenchError("trace is not UTF-8: %s" % exc)
    return strict_json_loads(text)


# ---------------------------------------------------------------------------
# CPU parsers: iotop rows, cumulative SYS_KSTAT snapshots, host CPU interval
# ---------------------------------------------------------------------------

_IOTOP_ROW_RE = re.compile(
    r"^t=(?P<real>\d+\.\d{2})s cpu (?P<user>\d+)% user (?P<sys>\d+)% sys "
    r"(?P<idle>\d+)% idle  disk r/w (?P<drd>\d+\.\d{2})/"
    r"(?P<dwr>\d+\.\d{2})  pipe r/w (?P<prd>\d+\.\d{2})/"
    r"(?P<pwr>\d+\.\d{2})  syscalls/s (?P<syscalls>\d+\.\d{2})  "
    r"switches/s (?P<switches>\d+\.\d{2})(?:  banks .*)?$"
)


def _centi(text, what):
    """Parse a non-negative decimal string with 2 decimals into integer cents."""
    if not re.fullmatch(r"\d+\.\d{2}", text):
        raise BenchError("%s must have exactly two decimals: %r" % (what, text))
    whole, frac = text.split(".")
    val = int(whole) * 100 + int(frac)
    if val > MAX_SEQ_INT:
        raise BenchError("%s out of range" % what)
    return val


def parse_iotop_rows(text):
    """Parse iotop -b system rows; row 0 is boot-inclusive, row 1+ interval."""
    if not isinstance(text, str) or not text.strip():
        raise BenchError("iotop transcript must be a non-empty string")
    rows = []
    for raw_line in text.splitlines():
        line = raw_line.strip("\r")
        if not line.startswith("t="):
            continue
        m = _IOTOP_ROW_RE.match(line)
        if not m:
            raise BenchError("malformed iotop system row: %r" % line[:100])
        real_cs = _centi(m.group("real"), "iotop t")
        if real_cs <= 0:
            raise BenchError("iotop row t= must be positive")
        user = _req_int(int(m.group("user")), "iotop user%", maximum=100)
        sys_pct = _req_int(int(m.group("sys")), "iotop sys%", maximum=100)
        idle = _req_int(int(m.group("idle")), "iotop idle%", maximum=100)
        if not 97 <= user + sys_pct + idle <= 101:
            raise BenchError("iotop CPU percentages must sum to ~100, got %d" %
                             (user + sys_pct + idle))
        rows.append({
            "index": len(rows),
            "scope": "boot_inclusive" if len(rows) == 0 else "interval",
            "real_cs": real_cs,
            "real_s": round(real_cs / 100.0, 6),
            "user_pct": user,
            "sys_pct": sys_pct,
            "idle_pct": idle,
            "disk_read_cs": _centi(m.group("drd"), "iotop disk read"),
            "disk_write_cs": _centi(m.group("dwr"), "iotop disk write"),
            "pipe_read_cs": _centi(m.group("prd"), "iotop pipe read"),
            "pipe_write_cs": _centi(m.group("pwr"), "iotop pipe write"),
            "syscalls_cs": _centi(m.group("syscalls"), "iotop syscalls/s"),
            "switches_cs": _centi(m.group("switches"), "iotop switches/s"),
        })
    if not rows:
        raise BenchError("iotop transcript contains no system rows")
    return rows


def _row_public(row):
    return {
        "index": row["index"],
        "scope": row["scope"],
        "real_s": row["real_s"],
        "user_pct": row["user_pct"],
        "sys_pct": row["sys_pct"],
        "idle_pct": row["idle_pct"],
        "disk_read_per_s": round(row["disk_read_cs"] / 100.0, 6),
        "disk_write_per_s": round(row["disk_write_cs"] / 100.0, 6),
        "pipe_read_per_s": round(row["pipe_read_cs"] / 100.0, 6),
        "pipe_write_per_s": round(row["pipe_write_cs"] / 100.0, 6),
        "syscalls_per_s": round(row["syscalls_cs"] / 100.0, 6),
        "switches_per_s": round(row["switches_cs"] / 100.0, 6),
    }


def _weighted_pct(rows, key):
    total = sum(r["real_cs"] for r in rows)
    return _ratio6(sum(r[key] * r["real_cs"] for r in rows), total, key)


def _weighted_rate(rows, key):
    total = sum(r["real_cs"] for r in rows)
    # rate_cs is hundredths of a unit/sec; multiply by row duration (cs) and
    # divide by 100 * total_cs to yield the exact time-weighted rate.
    return _ratio6(sum(r[key] * r["real_cs"] for r in rows),
                   100 * total, key)


def parse_iotop(text):
    rows = parse_iotop_rows(text)
    if len(rows) < 2:
        raise BenchError("iotop has a boot-inclusive row only; interval CPU "
                         "metrics require at least one delta row")
    boot = rows[0]
    interval_rows = rows[1:]
    total_cs = sum(r["real_cs"] for r in interval_rows)
    if total_cs <= 0:
        raise BenchError("iotop interval rows have zero duration")
    interval = {
        "scope": "interval",
        "source": "iotop_rows_1_plus",
        "excludes_boot_inclusive": True,
        "rows_aggregated": len(interval_rows),
        "window_s": round(total_cs / 100.0, 6),
        "user_pct": _weighted_pct(interval_rows, "user_pct"),
        "sys_pct": _weighted_pct(interval_rows, "sys_pct"),
        "idle_pct": _weighted_pct(interval_rows, "idle_pct"),
        "disk_read_per_s": _weighted_rate(interval_rows, "disk_read_cs"),
        "disk_write_per_s": _weighted_rate(interval_rows, "disk_write_cs"),
        "pipe_read_per_s": _weighted_rate(interval_rows, "pipe_read_cs"),
        "pipe_write_per_s": _weighted_rate(interval_rows, "pipe_write_cs"),
        "syscalls_per_s": _weighted_rate(interval_rows, "syscalls_cs"),
        "switches_per_s": _weighted_rate(interval_rows, "switches_cs"),
    }
    boot_public = {
        "scope": "boot_inclusive",
        "source": "iotop_row0",
        "included_in_interval_metrics": False,
        "real_s": boot["real_s"],
        "user_pct": boot["user_pct"],
        "sys_pct": boot["sys_pct"],
        "idle_pct": boot["idle_pct"],
        "disk_read_per_s": round(boot["disk_read_cs"] / 100.0, 6),
        "disk_write_per_s": round(boot["disk_write_cs"] / 100.0, 6),
        "pipe_read_per_s": round(boot["pipe_read_cs"] / 100.0, 6),
        "pipe_write_per_s": round(boot["pipe_write_cs"] / 100.0, 6),
        "syscalls_per_s": round(boot["syscalls_cs"] / 100.0, 6),
        "switches_per_s": round(boot["switches_cs"] / 100.0, 6),
    }
    return {
        "source": "iotop",
        "boot_inclusive_excluded_from_interval": True,
        "boot_inclusive": boot_public,
        "interval": interval,
        "rows": [_row_public(r) for r in rows],
    }


_SNAP_REQUIRED = ("host_monotonic_ns", "ticks", "idle_ticks", "kern_ticks",
                  "syscalls", "switches")
_SNAP_OPTIONAL = ("mli_reads", "mli_writes", "pipe_reads", "pipe_writes")


def parse_cpu_snapshots(snapshots):
    """Compute interval deltas from cumulative SYS_KSTAT snapshots.

    Snapshot 0 is boot-inclusive cumulative state and is emitted only under
    ``boot_inclusive``; interval fields are last-minus-first deltas and never
    include the boot-inclusive counter values.
    """
    _req_list(snapshots, "cpu.snapshots")
    if len(snapshots) < 2:
        raise BenchError("cpu.snapshots needs at least 2 cumulative samples "
                         "to compute an interval delta")
    clean = []
    prev_ns = None
    for idx, raw in enumerate(snapshots):
        what = "cpu.snapshots[%d]" % idx
        _check_keys(raw, _SNAP_REQUIRED, _SNAP_OPTIONAL, what)
        cur = {}
        for key in _SNAP_REQUIRED + _SNAP_OPTIONAL:
            val = raw.get(key, 0 if key in _SNAP_OPTIONAL else None)
            cur[key] = _req_int(val, "%s.%s" % (what, key))
        if prev_ns is not None and cur["host_monotonic_ns"] <= prev_ns:
            raise BenchError("%s host_monotonic_ns must strictly increase" % what)
        prev_ns = cur["host_monotonic_ns"]
        if clean:
            prev = clean[-1]
            for key in ("ticks", "idle_ticks", "kern_ticks", "syscalls",
                        "switches", "mli_reads", "mli_writes", "pipe_reads",
                        "pipe_writes"):
                if cur[key] < prev[key]:
                    raise BenchError("%s cumulative %s decreased" % (what, key))
            if cur["ticks"] <= prev["ticks"]:
                raise BenchError("%s cumulative ticks did not increase" % what)
        clean.append(cur)
    first = clean[0]
    last = clean[-1]
    delta = {key: last[key] - first[key] for key in
             ("ticks", "idle_ticks", "kern_ticks", "syscalls", "switches",
              "mli_reads", "mli_writes", "pipe_reads", "pipe_writes")}
    if delta["ticks"] <= 0:
        raise BenchError("cpu.snapshots interval ticks must be positive")
    if delta["idle_ticks"] > delta["ticks"]:
        raise BenchError("cpu.snapshots interval idle_ticks exceeds ticks")
    if delta["kern_ticks"] > delta["ticks"] - delta["idle_ticks"]:
        raise BenchError("cpu.snapshots interval kern_ticks exceeds busy ticks")
    user_ticks = delta["ticks"] - delta["idle_ticks"] - delta["kern_ticks"]
    idle_ticks = delta["idle_ticks"]
    sys_ticks = delta["kern_ticks"]
    window_s = round(delta["ticks"] / float(CPU_HZ), 6)
    interval = {
        "scope": "interval",
        "source": "snapshots_first_last_delta",
        "excludes_boot_inclusive": True,
        "ticks": delta["ticks"],
        "idle_ticks": idle_ticks,
        "kern_ticks": sys_ticks,
        "sys_ticks": sys_ticks,
        "user_ticks": user_ticks,
        "busy_ticks": delta["ticks"] - idle_ticks,
        "window_s": window_s,
        "user_pct": round(100.0 * user_ticks / delta["ticks"], 6),
        "sys_pct": round(100.0 * sys_ticks / delta["ticks"], 6),
        "idle_pct": round(100.0 * idle_ticks / delta["ticks"], 6),
        "syscalls": delta["syscalls"],
        "switches": delta["switches"],
        "mli_reads": delta["mli_reads"],
        "mli_writes": delta["mli_writes"],
        "pipe_reads": delta["pipe_reads"],
        "pipe_writes": delta["pipe_writes"],
        "syscalls_per_s": round(delta["syscalls"] / window_s, 6),
        "switches_per_s": round(delta["switches"] / window_s, 6),
        "mli_reads_per_s": round(delta["mli_reads"] / window_s, 6),
        "mli_writes_per_s": round(delta["mli_writes"] / window_s, 6),
        "pipe_reads_per_s": round(delta["pipe_reads"] / window_s, 6),
        "pipe_writes_per_s": round(delta["pipe_writes"] / window_s, 6),
    }
    boot = {
        "scope": "boot_inclusive",
        "source": "snapshots_first",
        "included_in_interval_metrics": False,
        "host_monotonic_ns": first["host_monotonic_ns"],
        "ticks": first["ticks"],
        "idle_ticks": first["idle_ticks"],
        "kern_ticks": first["kern_ticks"],
        "syscalls": first["syscalls"],
        "switches": first["switches"],
        "mli_reads": first["mli_reads"],
        "mli_writes": first["mli_writes"],
        "pipe_reads": first["pipe_reads"],
        "pipe_writes": first["pipe_writes"],
    }
    return {
        "source": "snapshots",
        "boot_inclusive_excluded_from_interval": True,
        "boot_inclusive": boot,
        "interval": interval,
    }


_HOST_CPU_KEYS = ("boot_inclusive_ns", "interval_user_ns", "interval_sys_ns",
                  "window_ns")


def parse_host_cpu(raw):
    what = "cpu.host_process_cpu"
    _check_keys(raw, _HOST_CPU_KEYS, (), what)
    vals = {k: _req_int(raw[k], "%s.%s" % (what, k)) for k in _HOST_CPU_KEYS}
    if vals["window_ns"] <= 0:
        raise BenchError("%s.window_ns must be positive" % what)
    window_s = _ns_to_s(vals["window_ns"])
    user_s = _ns_to_s(vals["interval_user_ns"])
    sys_s = _ns_to_s(vals["interval_sys_ns"])
    busy_ns = vals["interval_user_ns"] + vals["interval_sys_ns"]
    idle_ns = max(0, vals["window_ns"] - busy_ns)
    interval = {
        "scope": "interval",
        "source": "host_process_cpu_delta",
        "excludes_boot_inclusive": True,
        "window_s": window_s,
        "user_s": user_s,
        "sys_s": sys_s,
        "idle_s": _ns_to_s(idle_ns),
        "user_pct": round(100.0 * vals["interval_user_ns"] /
                          vals["window_ns"], 6),
        "sys_pct": round(100.0 * vals["interval_sys_ns"] /
                         vals["window_ns"], 6),
        "idle_pct": round(100.0 * idle_ns / vals["window_ns"], 6),
    }
    boot = {
        "scope": "boot_inclusive",
        "source": "host_process_cpu_before_run",
        "included_in_interval_metrics": False,
        "cumulative_cpu_s": _ns_to_s(vals["boot_inclusive_ns"]),
        "cumulative_cpu_ns": vals["boot_inclusive_ns"],
    }
    return {
        "source": "host_process_cpu",
        "boot_inclusive_excluded_from_interval": True,
        "boot_inclusive": boot,
        "interval": interval,
    }


def parse_cpu(raw):
    _check_keys(raw, (), ("iotop", "snapshots", "host_process_cpu"), "cpu")
    present = [k for k in ("iotop", "snapshots", "host_process_cpu")
               if k in raw]
    if len(present) != 1:
        raise BenchError("cpu must contain exactly one of iotop, snapshots, "
                         "host_process_cpu")
    kind = present[0]
    if kind == "iotop":
        _req_str(raw["iotop"], "cpu.iotop")
        return parse_iotop(raw["iotop"])
    if kind == "snapshots":
        return parse_cpu_snapshots(raw["snapshots"])
    return parse_host_cpu(raw["host_process_cpu"])


# ---------------------------------------------------------------------------
# Workload parsers / scoring
# ---------------------------------------------------------------------------

def _parse_idle_channel(raw, kind):
    what = "idle.%s" % kind
    _check_keys(raw, ("host_start_ns", "host_end_ns", "bytes", "failures"),
                (), what)
    start = _req_int(raw["host_start_ns"], "%s.host_start_ns" % what)
    end = _req_int(raw["host_end_ns"], "%s.host_end_ns" % what)
    if end <= start:
        raise BenchError("%s host_end_ns must exceed host_start_ns" % what)
    nbytes = _req_int(raw["bytes"], "%s.bytes" % what)
    failures = _req_int(raw["failures"], "%s.failures" % what)
    window_ns = end - start
    return {
        "kind": kind,
        "window_s": _ns_to_s(window_ns),
        "bytes": nbytes,
        "bytes_s": _ratio6(nbytes * 1_000_000_000, window_ns,
                           "%s.bytes_s" % what),
        "failures": failures,
        "pass": failures == 0,
        "_start_ns": start,
        "_end_ns": end,
    }


def _parse_requests(raw, kind):
    what = kind
    _req_list(raw, what)
    if not raw:
        raise BenchError("%s samples must be non-empty" % what)
    records = []
    for idx, rec in enumerate(raw):
        item_what = "%s[%d]" % (what, idx)
        required = ["host_start_ns", "host_end_ns", "bytes", "ok"]
        if kind == "fs":
            required.append("entries")
        _check_keys(rec, required, (), item_what)
        start = _req_int(rec["host_start_ns"], "%s.host_start_ns" % item_what)
        end = _req_int(rec["host_end_ns"], "%s.host_end_ns" % item_what)
        if end <= start:
            raise BenchError("%s host_end_ns must exceed host_start_ns" %
                             item_what)
        nbytes = _req_int(rec["bytes"], "%s.bytes" % item_what)
        ok = _req_bool(rec["ok"], "%s.ok" % item_what)
        entries = 0
        if kind == "fs":
            entries = _req_int(rec["entries"], "%s.entries" % item_what)
        records.append({
            "start": start,
            "end": end,
            "duration_ns": end - start,
            "bytes": nbytes,
            "entries": entries,
            "ok": ok,
        })
    successes = [r for r in records if r["ok"]]
    if not successes:
        raise BenchError("%s has no successful samples; cannot score tail "
                         "latency" % what)
    failures = len(records) - len(successes)
    window_ns = (max(r["end"] for r in records) -
                 min(r["start"] for r in records))
    if window_ns <= 0:
        raise BenchError("%s observed window must be positive" % what)
    stats = _stats_from_ns([r["duration_ns"] for r in successes])
    out = {
        "count": len(records),
        "ok_count": len(successes),
        "failures": failures,
        "window_s": _ns_to_s(window_ns),
        "bytes": sum(r["bytes"] for r in successes),
        "bytes_s": _ratio6(sum(r["bytes"] for r in successes) * 1_000_000_000,
                           window_ns, "%s.bytes_s" % what),
        "ops_s": _ratio6(len(successes) * 1_000_000_000, window_ns,
                         "%s.ops_s" % what),
        "pass": failures == 0,
        "_start_ns": min(r["start"] for r in records),
        "_end_ns": max(r["end"] for r in records),
    }
    out.update(stats)
    if kind == "fs":
        entries = sum(r["entries"] for r in successes)
        out["entries"] = entries
        out["entries_s"] = _ratio6(entries * 1_000_000_000, window_ns,
                                   "fs.entries_s")
    return out


def _jain_index(values):
    vals = [float(v) for v in values]
    if not vals:
        return 0.0
    s = sum(vals)
    sq = sum(v * v for v in vals)
    if sq <= 0:
        return 0.0
    return round((s * s) / (len(vals) * sq), 6)


def _parse_typing(raw, users):
    what = "typing"
    _req_list(raw, what)
    if users == 0:
        if raw:
            raise BenchError("users=0 must have no typing sessions")
        return {
            "expected_users": 0,
            "active_users": 0,
            "per_user": {},
            "overall": {
                **_empty_stats(),
                "bytes": 0,
                "bytes_s": 0.0,
                "window_s": 0.0,
                "failures": 0,
                "pass": True,
            },
            "fairness": {
                "applicable": False,
                "active_users": 0,
                "fair": True,
                "limit_ratio": FAIRNESS_MAX_RATIO,
                "max_min_p50_ratio": None,
                "max_min_p99_ratio": None,
                "sample_counts": {},
                "bytes_counts": {},
                "p50_s": {},
                "p99_s": {},
                "latency_jain_index": None,
                "sample_jain_index": None,
                "bytes_jain_index": None,
                "failure_users": [],
                "reasons": [],
            },
            "failures": 0,
            "pass": True,
            "_start_ns": None,
            "_end_ns": None,
        }
    if len(raw) != users:
        raise BenchError("typing must contain exactly %d sessions, got %d" %
                         (users, len(raw)))
    sessions = {}
    for idx, sess in enumerate(raw):
        item_what = "typing[%d]" % idx
        _check_keys(sess, ("user", "transport", "prompts", "failures"),
                    (), item_what)
        user = _req_int(sess["user"], "%s.user" % item_what,
                        maximum=users - 1)
        if user in sessions:
            raise BenchError("duplicate typing user %d" % user)
        transport = _req_str(sess["transport"], "%s.transport" % item_what,
                             ALLOWED_TRANSPORTS)
        failures = _req_int(sess["failures"], "%s.failures" % item_what)
        prompts = _req_list(sess["prompts"], "%s.prompts" % item_what)
        if len(prompts) < 2:
            raise BenchError("%s needs at least 2 prompt boundaries" %
                             item_what)
        clean_prompts = []
        prev_ns = None
        for pidx, p in enumerate(prompts):
            pwhat = "%s.prompts[%d]" % (item_what, pidx)
            _check_keys(p, ("host_monotonic_ns", "bytes"), (), pwhat)
            ns = _req_int(p["host_monotonic_ns"],
                          "%s.host_monotonic_ns" % pwhat)
            pbytes = _req_int(p["bytes"], "%s.bytes" % pwhat)
            if prev_ns is not None and ns <= prev_ns:
                raise BenchError("%s host_monotonic_ns must strictly increase"
                                 % pwhat)
            prev_ns = ns
            clean_prompts.append({"host_monotonic_ns": ns, "bytes": pbytes})
        sessions[user] = {
            "user": user,
            "transport": transport,
            "prompts": clean_prompts,
            "failures": failures,
        }
    missing = [u for u in range(users) if u not in sessions]
    if missing:
        raise BenchError("typing missing user(s): %s" % missing)

    per_user = {}
    per_user_ns = {}
    all_durations = []
    all_bytes = 0
    total_failures = 0
    min_start = None
    max_end = None
    for user in range(users):
        sess = sessions[user]
        prompts = sess["prompts"]
        durations = []
        for i in range(1, len(prompts)):
            d = (prompts[i]["host_monotonic_ns"] -
                 prompts[i - 1]["host_monotonic_ns"])
            if d <= 0:
                raise BenchError("typing user %d non-positive interval" % user)
            durations.append(d)
        start = prompts[0]["host_monotonic_ns"]
        end = prompts[-1]["host_monotonic_ns"]
        nbytes = sum(p["bytes"] for p in prompts)
        window_ns = end - start
        stats = _stats_from_ns(durations)
        ordered = sorted(durations)
        per_user_ns[str(user)] = {
            "p50_ns": _percentile_rank(ordered, 50),
            "p99_ns": _percentile_rank(ordered, 99),
        }
        user_out = {
            "transport": sess["transport"],
            "failures": sess["failures"],
            "bytes": nbytes,
            "bytes_s": _ratio6(nbytes * 1_000_000_000, window_ns,
                               "typing.user%d.bytes_s" % user),
            "window_s": _ns_to_s(window_ns),
            "pass": sess["failures"] == 0,
        }
        user_out.update(stats)
        per_user[str(user)] = user_out
        all_durations.extend(durations)
        all_bytes += nbytes
        total_failures += sess["failures"]
        min_start = start if min_start is None else min(min_start, start)
        max_end = end if max_end is None else max(max_end, end)

    window_ns = max_end - min_start
    if window_ns <= 0:
        raise BenchError("typing observed window must be positive")
    overall_stats = _stats_from_ns(all_durations)
    overall = dict(overall_stats)
    overall.update({
        "expected_users": users,
        "active_users": len(per_user),
        "bytes": all_bytes,
        "bytes_s": _ratio6(all_bytes * 1_000_000_000, window_ns,
                           "typing.bytes_s"),
        "window_s": _ns_to_s(window_ns),
        "failures": total_failures,
        "pass": total_failures == 0 and
                all(v["pass"] for v in per_user.values()),
    })

    failure_users = sorted(
        int(u) for u, st in per_user.items()
        if st["failures"] > 0 or st["n"] < 1 or not st["pass"])
    p50s = {str(u): per_user[str(u)]["p50_s"] for u in range(users)}
    p99s = {str(u): per_user[str(u)]["p99_s"] for u in range(users)}
    # Fairness ratios and the latency Jain index use raw integer-ns
    # percentiles (each >= 1, enforced by _stats_from_ns), never the
    # microsecond-rounded *_s values: a sub-500 ns interval rounds to
    # 0.0 s and would silently bypass the ratio check or divide by zero.
    p50_ns_vals = [per_user_ns[str(u)]["p50_ns"] for u in range(users)]
    p99_ns_vals = [per_user_ns[str(u)]["p99_ns"] for u in range(users)]
    max_min_p50 = round(max(p50_ns_vals) / min(p50_ns_vals), 6)
    max_min_p99 = round(max(p99_ns_vals) / min(p99_ns_vals), 6)
    sample_counts = {str(u): per_user[str(u)]["n"] for u in range(users)}
    bytes_counts = {str(u): per_user[str(u)]["bytes"] for u in range(users)}
    sample_jain = _jain_index([per_user[str(u)]["n"] for u in range(users)])
    latency_jain = _jain_index([1.0 / v for v in p99_ns_vals])
    bytes_jain = _jain_index([bytes_counts[str(u)] for u in range(users)])
    fairness_reasons = []
    if failure_users:
        fairness_reasons.append("failure users: %s" % failure_users)
    if max_min_p50 is not None and max_min_p50 > FAIRNESS_MAX_RATIO:
        fairness_reasons.append("p50 spread %.6f > %.6f" %
                                (max_min_p50, FAIRNESS_MAX_RATIO))
    if max_min_p99 is not None and max_min_p99 > FAIRNESS_MAX_RATIO:
        fairness_reasons.append("p99 spread %.6f > %.6f" %
                                (max_min_p99, FAIRNESS_MAX_RATIO))
    if min(sample_counts.values()) < 1:
        fairness_reasons.append("a user has no latency samples")
    fairness = {
        "applicable": True,
        "active_users": users,
        "fair": len(fairness_reasons) == 0,
        "limit_ratio": FAIRNESS_MAX_RATIO,
        "max_min_p50_ratio": max_min_p50,
        "max_min_p99_ratio": max_min_p99,
        "sample_counts": sample_counts,
        "bytes_counts": bytes_counts,
        "p50_s": p50s,
        "p99_s": p99s,
        "latency_jain_index": latency_jain,
        "sample_jain_index": sample_jain,
        "bytes_jain_index": bytes_jain,
        "failure_users": failure_users,
        "reasons": fairness_reasons,
    }
    return {
        "expected_users": users,
        "active_users": users,
        "per_user": per_user,
        "overall": overall,
        "fairness": fairness,
        "failures": total_failures,
        "pass": total_failures == 0 and
                all(v["pass"] for v in per_user.values()) and
                fairness["fair"],
        "_start_ns": min_start,
        "_end_ns": max_end,
    }


def _strip_private(obj):
    if isinstance(obj, dict):
        return {k: _strip_private(v) for k, v in obj.items()
                if not k.startswith("_")}
    if isinstance(obj, list):
        return [_strip_private(v) for v in obj]
    return obj


def parse_run(raw_run, expected_cache_state=None, expected_users=None):
    _check_keys(raw_run,
                ("cache_state", "users", "idle", "typing", "http", "fs",
                 "cpu"),
                (), "run")
    cache_state = _req_str(raw_run["cache_state"], "run.cache_state",
                           CACHE_STATES)
    users = _req_int(raw_run["users"], "run.users")
    if users not in USERS:
        raise BenchError("run.users must be one of 0,1,2,4; got %d" % users)
    if expected_cache_state is not None and cache_state != expected_cache_state:
        raise BenchError("run cache state mismatch: expected %s got %s" %
                         (expected_cache_state, cache_state))
    if expected_users is not None and users != expected_users:
        raise BenchError("run users mismatch: expected %d got %d" %
                         (expected_users, users))

    idle = _check_keys(raw_run["idle"], ("telnet", "serial"), (), "idle")
    idle_telnet = _parse_idle_channel(idle["telnet"], "telnet")
    idle_serial = _parse_idle_channel(idle["serial"], "serial")
    typing = _parse_typing(raw_run["typing"], users)
    http = _parse_requests(raw_run["http"], "http")
    fs = _parse_requests(raw_run["fs"], "fs")
    cpu = parse_cpu(raw_run["cpu"])

    starts = [idle_telnet["_start_ns"], idle_serial["_start_ns"],
              http["_start_ns"], fs["_start_ns"]]
    ends = [idle_telnet["_end_ns"], idle_serial["_end_ns"],
            http["_end_ns"], fs["_end_ns"]]
    if typing["_start_ns"] is not None:
        starts.append(typing["_start_ns"])
        ends.append(typing["_end_ns"])
    wall_ns = max(ends) - min(starts)
    if wall_ns <= 0:
        raise BenchError("run observed wall window must be positive")

    workloads = {
        "idle_telnet": idle_telnet,
        "idle_serial": idle_serial,
        "typing": typing["overall"],
        "http": http,
        "fs": fs,
    }
    workloads["typing"]["fairness"] = typing["fairness"]
    workloads["typing"]["per_user"] = typing["per_user"]
    workloads["typing"]["expected_users"] = typing["expected_users"]
    workloads["typing"]["active_users"] = typing["active_users"]

    transports = {"telnet": 0, "serial": 0, "local_vc": 0}
    for st in typing["per_user"].values():
        transports[st["transport"]] += 1
    topology = {
        "users": users,
        "cache_state": cache_state,
        "idle_telnet_channels": 1,
        "idle_serial_channels": 1,
        "active_typing_users": typing["active_users"],
        "typing_transports": transports,
        "prompt_clock": "host_monotonic",
    }

    reasons = []
    op_failures = 0
    for name in ("idle_telnet", "idle_serial", "typing", "http", "fs"):
        wl = workloads[name]
        op_failures += wl["failures"]
        if wl["failures"] > 0:
            reasons.append("%s: %d failure(s)" % (name, wl["failures"]))
        if not wl["pass"] and wl["failures"] == 0:
            reasons.append("%s: failed" % name)
    fairness_bad = 0
    if typing["fairness"]["applicable"] and not typing["fairness"]["fair"]:
        fairness_bad = 1
        reasons.append("typing fairness: %s" %
                       "; ".join(typing["fairness"]["reasons"]))
    failure_count = op_failures + fairness_bad
    run_out = {
        "cache_state": cache_state,
        "users": users,
        "observed_wall_s": _ns_to_s(wall_ns),
        "topology": topology,
        "workloads": _strip_private(workloads),
        "cpu": cpu,
        "failures": op_failures,
        "failure_count": failure_count,
        "failure_reasons": reasons,
        "pass": len(reasons) == 0,
    }
    return run_out


# ---------------------------------------------------------------------------
# Trace document scoring / report building
# ---------------------------------------------------------------------------

def _normalize_selection(users_list, cache_states):
    users = []
    for u in users_list:
        if not _is_seq_int(u) or u not in USERS:
            raise BenchError("user list items must be 0,1,2,4")
        if u in users:
            raise BenchError("duplicate user in selection: %d" % u)
        users.append(u)
    if not users:
        raise BenchError("user selection must not be empty")
    users = sorted(users)
    states = []
    for s in cache_states:
        if s not in CACHE_STATES:
            raise BenchError("cache state must be cold or warm")
        if s in states:
            raise BenchError("duplicate cache state: %s" % s)
        states.append(s)
    if not states:
        raise BenchError("cache-state selection must not be empty")
    states = [s for s in CACHE_STATES if s in states]
    return tuple(users), tuple(states)


def _validate_trace_provenance(raw):
    """Validate closed trace provenance required for EMU_TRACE evidence.

    The fields are self-declared by the trace producer; validation here is
    shape/format only and is NOT checked against a card file or git.
    """
    what = "trace.provenance"
    _check_keys(raw,
                ("schema", "emulator", "card_image_sha256",
                 "candidate_sha"), (), what)
    if raw["schema"] != PROVENANCE_SCHEMA:
        raise BenchError("%s.schema must be %s, got %r" %
                         (what, PROVENANCE_SCHEMA, raw["schema"]))
    emulator = _req_str(raw["emulator"], "%s.emulator" % what)
    card_sha = _req_str(raw["card_image_sha256"],
                        "%s.card_image_sha256" % what)
    if not re.fullmatch(r"[0-9a-f]{64}", card_sha):
        raise BenchError("%s.card_image_sha256 must be 64 lowercase hex" %
                         what)
    candidate_sha = _req_str(raw["candidate_sha"],
                             "%s.candidate_sha" % what)
    if not re.fullmatch(r"[0-9a-f]{40}", candidate_sha):
        raise BenchError("%s.candidate_sha must be 40 lowercase hex" % what)
    return {
        "schema": PROVENANCE_SCHEMA,
        "emulator": emulator,
        "card_image_sha256": card_sha,
        "candidate_sha": candidate_sha,
    }


def score_trace_document(doc, users_list=USERS, cache_states=CACHE_STATES,
                         mode="trace", evidence_class=None,
                         target_override=None):
    users_sel, states_sel = _normalize_selection(users_list, cache_states)
    _check_keys(doc, ("schema", "runs"), ("target", "provenance"), "trace")
    if doc["schema"] != TRACE_SCHEMA:
        raise BenchError("trace schema must be %s, got %r" %
                         (TRACE_SCHEMA, doc["schema"]))
    target = target_override
    if target is None:
        target = doc.get("target", "unspecified")
        _req_str(target, "trace.target")
    provenance = None
    if "provenance" in doc:
        provenance = _validate_trace_provenance(doc["provenance"])
        if doc.get("target") == "mock-deterministic":
            raise BenchError("mock-deterministic trace cannot carry emulator "
                             "provenance")
    runs_raw = _req_list(doc["runs"], "trace.runs")
    expected = {(s, u) for s in states_sel for u in users_sel}
    seen = set()
    for idx, raw_run in enumerate(runs_raw):
        what = "trace.runs[%d]" % idx
        _req_dict(raw_run, what)
        if "cache_state" not in raw_run or "users" not in raw_run:
            raise BenchError("%s missing cache_state/users" % what)
        state = _req_str(raw_run["cache_state"], "%s.cache_state" % what,
                         CACHE_STATES)
        users = _req_int(raw_run["users"], "%s.users" % what)
        if users not in USERS:
            raise BenchError("%s.users must be one of 0,1,2,4" % what)
        combo = (state, users)
        if combo not in expected:
            raise BenchError("%s has unexpected (cache_state=%s, users=%d)" %
                             (what, state, users))
        if combo in seen:
            raise BenchError("duplicate trace run (cache_state=%s, users=%d)" %
                             combo)
        seen.add(combo)
    missing = sorted(expected - seen)
    if missing:
        raise BenchError("trace missing run(s): %s" %
                         ", ".join("%s/%d" % c for c in missing))

    parsed_runs = []
    for raw_run in runs_raw:
        parsed_runs.append(parse_run(raw_run,
                                     expected_cache_state=raw_run["cache_state"],
                                     expected_users=raw_run["users"]))
    if evidence_class is None:
        if mode == "trace":
            if provenance is not None:
                evidence_class = "EMU_TRACE"
            elif target == "mock-deterministic":
                evidence_class = "MOCK"
            else:
                evidence_class = "TRACE_UNATTESTED"
        elif mode == "mock":
            evidence_class = "MOCK"
        else:
            evidence_class = "HOST_LIVE"
    elif mode == "trace" and evidence_class == "EMU_TRACE":
        if provenance is None:
            raise BenchError("EMU_TRACE requires validated trace provenance")
    return _report_from_parsed_runs(parsed_runs, users_sel, states_sel,
                                    mode=mode,
                                    evidence_class=evidence_class,
                                    target=target,
                                    provenance=provenance)


# ---------------------------------------------------------------------------
# Deterministic mock trace and report
# ---------------------------------------------------------------------------

def _mock_iotop(cache_state, users):
    cold = cache_state == "cold"
    boot_real = 4321.00 + users * 17.0 + (0.0 if cold else 100.0)
    boot_user = 5 + users
    boot_sys = 2
    boot_idle = 100 - boot_user - boot_sys
    lines = [
        "t=%.2fs cpu %d%% user %d%% sys %d%% idle  disk r/w 1.25/2.50  "
        "pipe r/w 0.50/0.25  syscalls/s 12.00  switches/s 24.00  "
        "banks 8/32 free (lazy 0, pool 4/8)  oft 2/16  pipes 0/8" %
        (boot_real, boot_user, boot_sys, boot_idle)
    ]
    base_user = (12 if cold else 8) + 3 * users
    for j in range(2):
        user = base_user + j
        sys_pct = 3
        idle = 100 - user - sys_pct
        lines.append(
            "t=0.50s cpu %d%% user %d%% sys %d%% idle  disk r/w 4.00/6.00  "
            "pipe r/w 1.00/0.50  syscalls/s %d.00  switches/s %d.00  "
            "banks 8/32 free (lazy 0, pool 4/8)  oft 2/16  pipes 0/8" %
            (user, sys_pct, idle, 20 + users + j, 30 + users + j))
    return "\n".join(lines) + "\n"


def _mock_run(cache_state, users):
    cold = cache_state == "cold"
    base = 10_000_000_000_000 + (0 if cold else 5_000_000) + \
        users * 1_000_000_000
    idle_ns = 1_000_000_000 if cold else 800_000_000
    idle = {
        "telnet": {
            "host_start_ns": base,
            "host_end_ns": base + idle_ns,
            "bytes": 0,
            "failures": 0,
        },
        "serial": {
            "host_start_ns": base,
            "host_end_ns": base + idle_ns,
            "bytes": 0,
            "failures": 0,
        },
    }
    typing = []
    if users > 0:
        transports = ("telnet", "serial", "local_vc", "local_vc")
        for u in range(users):
            t = base + 10_000_000 + u * 100_000_000
            prompts = [{"host_monotonic_ns": t, "bytes": 0}]
            for i in range(5):
                interval = ((20_000_000 if cold else 12_000_000) *
                            (1 + users) + (u + 1) * 500_000 + i * 250_000)
                t += interval
                # bytes transferred between the two prompt boundaries
                nbytes = 64 + 16 * u + 8 * i
                prompts.append({"host_monotonic_ns": t, "bytes": nbytes})
            typing.append({
                "user": u,
                "transport": transports[u],
                "prompts": prompts,
                "failures": 0,
            })
    http = []
    for i in range(4):
        start = base + 2_000_000_000 + i * 100_000_000
        dur = ((30_000_000 if cold else 18_000_000) * (1 + users) +
               i * 2_000_000)
        http.append({
            "host_start_ns": start,
            "host_end_ns": start + dur,
            "bytes": 512 + i * 64,
            "ok": True,
        })
    fs = []
    for i in range(2):
        start = base + 3_000_000_000 + i * 200_000_000
        dur = ((120_000_000 if cold else 80_000_000) * (1 + users) +
               i * 5_000_000)
        fs.append({
            "host_start_ns": start,
            "host_end_ns": start + dur,
            "entries": 212,
            "bytes": 4096 + i * 256,
            "ok": True,
        })
    return {
        "cache_state": cache_state,
        "users": users,
        "idle": idle,
        "typing": typing,
        "http": http,
        "fs": fs,
        "cpu": {"iotop": _mock_iotop(cache_state, users)},
    }


def build_mock_trace(users_list=USERS, cache_states=CACHE_STATES):
    users_sel, states_sel = _normalize_selection(users_list, cache_states)
    runs = []
    for state in states_sel:
        for users in users_sel:
            runs.append(_mock_run(state, users))
    return {
        "schema": TRACE_SCHEMA,
        "target": "mock-deterministic",
        "runs": runs,
    }


def run_mock(users_list=USERS, cache_states=CACHE_STATES):
    users_sel, states_sel = _normalize_selection(users_list, cache_states)
    trace = build_mock_trace(users_sel, states_sel)
    return score_trace_document(trace, users_sel, states_sel, mode="mock",
                                evidence_class="MOCK")


def run_trace(trace_path, users_list=USERS, cache_states=CACHE_STATES):
    users_sel, states_sel = _normalize_selection(users_list, cache_states)
    doc = load_trace_file(trace_path)
    return score_trace_document(doc, users_sel, states_sel, mode="trace")


# ---------------------------------------------------------------------------
# Bounded HOST live driver (loopback telnet TCP, PTY serial, HTTP, repo FS)
# ---------------------------------------------------------------------------

def _read_until_prompt_socket(sock, buf, timeout_s=2.0):
    deadline = time.monotonic() + timeout_s
    marker = b"msh$ "
    while True:
        pos = buf.find(marker)
        if pos >= 0:
            data = bytes(buf[:pos + len(marker)])
            del buf[:pos + len(marker)]
            return data
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise BenchError("live telnet prompt timeout")
        sock.settimeout(max(0.01, remaining))
        try:
            chunk = sock.recv(4096)
        except socket.timeout:
            raise BenchError("live telnet prompt timeout")
        if not chunk:
            raise BenchError("live telnet connection closed before prompt")
        buf.extend(chunk)


class _TelnetSession:
    def __init__(self, delay_s):
        self.delay_s = delay_s
        self.bytes_total = 0
        self._bytes_lock = threading.Lock()
        self._echo_error = None
        self._closed = False
        self._listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._listener.bind(("127.0.0.1", 0))
        self._listener.listen(1)
        self.port = self._listener.getsockname()[1]
        self._accepted = None
        self._accept_error = None
        self._accept_evt = threading.Event()
        self._accept_thread = threading.Thread(target=self._accept, daemon=True)
        self._accept_thread.start()
        self._conn = socket.create_connection(("127.0.0.1", self.port),
                                              timeout=2.0)
        self._conn.settimeout(2.0)
        if not self._accept_evt.wait(timeout=2.0):
            self.close()
            raise BenchError("live telnet accept timeout")
        if self._accept_error is not None:
            err = self._accept_error
            self.close()
            raise BenchError("live telnet accept failed: %s" % err)
        self._srv = self._accepted
        self._srv.settimeout(2.0)
        self._stop = threading.Event()
        self._worker = threading.Thread(target=self._echo_loop, daemon=True)
        self._worker.start()
        self._buf = bytearray()
        self._initial = self.read_until_prompt()

    def _accept(self):
        try:
            conn, _ = self._listener.accept()
            self._accepted = conn
        except OSError as exc:
            self._accept_error = exc
        finally:
            self._accept_evt.set()

    def _add_bytes(self, n):
        if n:
            with self._bytes_lock:
                self.bytes_total += n

    def _echo_loop(self):
        buf = bytearray()
        try:
            self._srv.sendall(b"msh$ ")
            while not self._stop.is_set():
                try:
                    chunk = self._srv.recv(4096)
                except socket.timeout:
                    continue
                if not chunk:
                    if not self._stop.is_set():
                        self._echo_error = BenchError(
                            "live telnet peer closed")
                    break
                buf.extend(chunk)
                while b"\n" in buf:
                    pos = buf.index(b"\n")
                    del buf[:pos + 1]
                    time.sleep(self.delay_s)
                    if self._stop.is_set():
                        return
                    msg = b"OK\r\nmsh$ "
                    self._srv.sendall(msg)
        except OSError as exc:
            if not self._stop.is_set():
                self._echo_error = exc

    def _drain_unsolicited(self):
        unsolicited = len(self._buf)
        self._buf.clear()
        try:
            for _ in range(64):
                r, _, _ = select.select([self._conn], [], [], 0)
                if not r:
                    break
                chunk = self._conn.recv(4096)
                if not chunk:
                    raise BenchError("live telnet connection closed")
                unsolicited += len(chunk)
        finally:
            self._add_bytes(unsolicited)
        return unsolicited

    def read_until_prompt(self, timeout_s=IDLE_PROBE_TIMEOUT_S):
        data = _read_until_prompt_socket(self._conn, self._buf,
                                         timeout_s=timeout_s)
        self._add_bytes(len(data))
        return time.monotonic_ns()

    def send_line(self, line):
        msg = line + b"\n"
        self._conn.sendall(msg)
        self._add_bytes(len(msg))

    def probe_idle(self, timeout_s=IDLE_PROBE_TIMEOUT_S):
        baseline = self.bytes_total
        unsolicited = 0
        failures = 0
        details = []
        try:
            if self._echo_error is not None:
                raise BenchError("live telnet echo worker failed: %s" %
                                 self._echo_error)
            unsolicited += self._drain_unsolicited()
            self.send_line(IDLE_PROBE_LINE)
            self.read_until_prompt(timeout_s=timeout_s)
            unsolicited += self._drain_unsolicited()
            if self._echo_error is not None:
                raise BenchError("live telnet echo worker failed: %s" %
                                 self._echo_error)
            if unsolicited:
                failures += 1
                details.append("unsolicited bytes: %d" % unsolicited)
        except (OSError, ValueError, BenchError, socket.timeout) as exc:
            failures += 1
            details.append(str(exc))
        return {
            "ok": failures == 0,
            "bytes": self.bytes_total - baseline,
            "unsolicited_bytes": unsolicited,
            "failures": failures,
            "detail": "; ".join(details),
        }

    def close(self):
        if self._closed:
            return
        self._closed = True
        if hasattr(self, "_stop"):
            self._stop.set()
        for sock in (getattr(self, "_conn", None),
                     getattr(self, "_srv", None)):
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass
        try:
            self._listener.close()
        except OSError:
            pass
        for th in (getattr(self, "_worker", None),
                   getattr(self, "_accept_thread", None)):
            if th is not None and th is not threading.current_thread():
                th.join(timeout=1.0)


class _PtySession:
    """Serial/local-VC style PTY endpoint: host uses master, worker uses slave."""

    def __init__(self, delay_s):
        self.delay_s = delay_s
        self.bytes_total = 0
        self._bytes_lock = threading.Lock()
        self._echo_error = None
        self._closed = False
        self._master, self._slave = pty.openpty()
        tty.setraw(self._slave)
        self._stop = threading.Event()
        self._buf = bytearray()
        self._write_raw(b"msh$ ")
        self._worker = threading.Thread(target=self._echo_loop, daemon=True)
        self._worker.start()
        self._initial = self.read_until_prompt()

    def _add_bytes(self, n):
        if n:
            with self._bytes_lock:
                self.bytes_total += n

    def _write_raw(self, data):
        os.write(self._slave, data)

    def _echo_loop(self):
        buf = bytearray()
        try:
            while not self._stop.is_set():
                r, _, _ = select.select([self._slave], [], [], 0.05)
                if not r:
                    continue
                chunk = os.read(self._slave, 4096)
                if not chunk:
                    if not self._stop.is_set():
                        self._echo_error = BenchError("live PTY peer closed")
                    break
                buf.extend(chunk)
                while b"\n" in buf:
                    pos = buf.index(b"\n")
                    del buf[:pos + 1]
                    time.sleep(self.delay_s)
                    if self._stop.is_set():
                        return
                    self._write_raw(b"OK\r\nmsh$ ")
        except OSError as exc:
            if not self._stop.is_set():
                self._echo_error = exc

    def _drain_unsolicited(self):
        unsolicited = len(self._buf)
        self._buf.clear()
        try:
            for _ in range(64):
                r, _, _ = select.select([self._master], [], [], 0)
                if not r:
                    break
                chunk = os.read(self._master, 4096)
                if not chunk:
                    raise BenchError("live PTY closed")
                unsolicited += len(chunk)
        finally:
            self._add_bytes(unsolicited)
        return unsolicited

    def read_until_prompt(self, timeout_s=IDLE_PROBE_TIMEOUT_S):
        marker = b"msh$ "
        deadline = time.monotonic() + timeout_s
        while True:
            pos = self._buf.find(marker)
            if pos >= 0:
                data = bytes(self._buf[:pos + len(marker)])
                del self._buf[:pos + len(marker)]
                self._add_bytes(len(data))
                return time.monotonic_ns()
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise BenchError("live PTY prompt timeout")
            r, _, _ = select.select([self._master], [], [],
                                    min(0.05, remaining))
            if r:
                chunk = os.read(self._master, 4096)
                if not chunk:
                    raise BenchError("live PTY closed before prompt")
                self._buf.extend(chunk)

    def send_line(self, line):
        msg = line + b"\n"
        os.write(self._master, msg)
        self._add_bytes(len(msg))

    def probe_idle(self, timeout_s=IDLE_PROBE_TIMEOUT_S):
        baseline = self.bytes_total
        unsolicited = 0
        failures = 0
        details = []
        try:
            if self._echo_error is not None:
                raise BenchError("live PTY echo worker failed: %s" %
                                 self._echo_error)
            unsolicited += self._drain_unsolicited()
            self.send_line(IDLE_PROBE_LINE)
            self.read_until_prompt(timeout_s=timeout_s)
            unsolicited += self._drain_unsolicited()
            if self._echo_error is not None:
                raise BenchError("live PTY echo worker failed: %s" %
                                 self._echo_error)
            if unsolicited:
                failures += 1
                details.append("unsolicited bytes: %d" % unsolicited)
        except (OSError, ValueError, BenchError, socket.timeout) as exc:
            failures += 1
            details.append(str(exc))
        return {
            "ok": failures == 0,
            "bytes": self.bytes_total - baseline,
            "unsolicited_bytes": unsolicited,
            "failures": failures,
            "detail": "; ".join(details),
        }

    def close(self):
        if self._closed:
            return
        self._closed = True
        self._stop.set()
        try:
            self._worker.join(timeout=1.0)
        except RuntimeError:
            pass
        for fd in (self._master, self._slave):
            try:
                os.close(fd)
            except OSError:
                pass


class _LiveHttpHandler(http.server.BaseHTTPRequestHandler):
    payload = b"a2-2977-live-http-payload\n"

    def do_GET(self):  # noqa: N802 (http.server API name)
        body = self.payload
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):  # silence server stderr
        return


class _LiveHttpServer(http.server.ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def _make_fixture(root):
    root.mkdir(parents=True, exist_ok=True)
    n = 0
    for d in range(4):
        sub = root / ("d%d" % d)
        sub.mkdir(exist_ok=True)
        for f in range(4):
            data = bytes(((d * 16 + f * 7 + i) & 0xFF) for i in range(256))
            (sub / ("f%d.bin" % f)).write_bytes(data)
            n += 1
    return n


def _traverse_fixture(root):
    entries = 0
    nbytes = 0
    for dirpath, _dirnames, filenames in os.walk(root):
        for name in filenames:
            entries += 1
            with open(os.path.join(dirpath, name), "rb") as fh:
                while True:
                    chunk = fh.read(4096)
                    if not chunk:
                        break
                    nbytes += len(chunk)
    return entries, nbytes


def _live_run_once(cache_state, users, fixture_root, ops_per_user, http_ops,
                   fs_ops):
    sessions = []
    server = None
    http_thread = None
    fs_thread = None
    try:
        idle_telnet = _TelnetSession(delay_s=0.0)
        sessions.append(idle_telnet)
        idle_serial = _PtySession(delay_s=0.0)
        sessions.append(idle_serial)
        active = []
        transports = ("telnet", "serial", "local_vc", "local_vc")
        for u in range(users):
            if transports[u] == "telnet":
                sess = _TelnetSession(delay_s=LIVE_DELAY_S)
            else:
                sess = _PtySession(delay_s=LIVE_DELAY_S)
            sessions.append(sess)
            active.append((u, transports[u], sess))

        # Loopback HTTP fixture server.
        server = _LiveHttpServer(("127.0.0.1", 0), _LiveHttpHandler)
        port = server.server_address[1]
        server_thread = threading.Thread(target=server.serve_forever,
                                         kwargs={"poll_interval": 0.02},
                                         daemon=True)
        server_thread.start()

        results = {}
        errors = []
        lock = threading.Lock()
        start_evt = threading.Event()

        def typing_worker(u, transport, sess):
            try:
                start_evt.wait(timeout=5.0)
                if not start_evt.is_set():
                    raise BenchError("live typing start event timeout")
                t0 = time.monotonic_ns()
                prompts = [{"host_monotonic_ns": t0, "bytes": 0}]
                last_bytes = sess.bytes_total
                for i in range(ops_per_user):
                    sess.send_line(("echo tick-%d-" % i).encode() +
                                   str(u).encode())
                    t1 = sess.read_until_prompt()
                    delta_bytes = sess.bytes_total - last_bytes
                    last_bytes = sess.bytes_total
                    prompts.append({"host_monotonic_ns": t1,
                                    "bytes": delta_bytes})
                with lock:
                    results[("typing", u)] = {
                        "user": u,
                        "transport": transport,
                        "prompts": prompts,
                        "failures": 0,
                    }
            except Exception as exc:  # validate/cleanup below
                with lock:
                    errors.append("typing user %d: %s" % (u, exc))

        def http_worker():
            try:
                start_evt.wait(timeout=5.0)
                if not start_evt.is_set():
                    raise BenchError("live HTTP start event timeout")
                recs = []
                for _ in range(http_ops):
                    start = time.monotonic_ns()
                    ok = True
                    nbytes = 0
                    conn = None
                    try:
                        conn = http.client.HTTPConnection("127.0.0.1", port,
                                                          timeout=5.0)
                        conn.request("GET", "/")
                        resp = conn.getresponse()
                        body = resp.read()
                        nbytes = len(body)
                        ok = resp.status == 200
                    except Exception:
                        ok = False
                    finally:
                        if conn is not None:
                            try:
                                conn.close()
                            except OSError:
                                pass
                    end = time.monotonic_ns()
                    if end <= start:
                        end = start + 1
                    recs.append({
                        "host_start_ns": start,
                        "host_end_ns": end,
                        "bytes": nbytes,
                        "ok": ok,
                    })
                with lock:
                    results["http"] = recs
            except Exception as exc:
                with lock:
                    errors.append("http: %s" % exc)

        def fs_worker():
            try:
                start_evt.wait(timeout=5.0)
                if not start_evt.is_set():
                    raise BenchError("live FS start event timeout")
                recs = []
                for _ in range(fs_ops):
                    start = time.monotonic_ns()
                    ok = True
                    entries = 0
                    nbytes = 0
                    try:
                        entries, nbytes = _traverse_fixture(fixture_root)
                    except Exception:
                        ok = False
                    end = time.monotonic_ns()
                    if end <= start:
                        end = start + 1
                    recs.append({
                        "host_start_ns": start,
                        "host_end_ns": end,
                        "entries": entries,
                        "bytes": nbytes,
                        "ok": ok,
                    })
                with lock:
                    results["fs"] = recs
            except Exception as exc:
                with lock:
                    errors.append("fs: %s" % exc)

        typing_threads = []
        for u, transport, sess in active:
            th = threading.Thread(target=typing_worker,
                                  args=(u, transport, sess), daemon=True)
            typing_threads.append(th)
        http_thread = threading.Thread(target=http_worker, daemon=True)
        fs_thread = threading.Thread(target=fs_worker, daemon=True)
        for th in typing_threads + [http_thread, fs_thread]:
            th.start()

        ru0 = resource.getrusage(resource.RUSAGE_SELF)
        boot_cpu_ns = time.process_time_ns()
        t_start = time.monotonic_ns()
        start_evt.set()
        for th in typing_threads + [http_thread, fs_thread]:
            th.join(timeout=10.0)
            if th.is_alive():
                with lock:
                    errors.append("worker thread timeout")
        t_end = time.monotonic_ns()
        if t_end <= t_start:
            t_end = t_start + 1
        probe_telnet = idle_telnet.probe_idle()
        probe_serial = idle_serial.probe_idle()
        t_idle_end = time.monotonic_ns()
        if t_idle_end <= t_end:
            t_idle_end = t_end + 1
        ru1 = resource.getrusage(resource.RUSAGE_SELF)
        if errors:
            raise BenchError("live host run failed: %s" % "; ".join(errors))

        user_ns = max(0, int(round((ru1.ru_utime - ru0.ru_utime) * 1e9)))
        sys_ns = max(0, int(round((ru1.ru_stime - ru0.ru_stime) * 1e9)))
        idle = {
            "telnet": {
                "host_start_ns": t_start,
                "host_end_ns": t_idle_end,
                "bytes": probe_telnet["bytes"],
                "failures": probe_telnet["failures"],
            },
            "serial": {
                "host_start_ns": t_start,
                "host_end_ns": t_idle_end,
                "bytes": probe_serial["bytes"],
                "failures": probe_serial["failures"],
            },
        }
        typing = [results[("typing", u)] for u in range(users)]
        http_recs = results.get("http")
        fs_recs = results.get("fs")
        if not http_recs or not fs_recs:
            raise BenchError("live host run missing HTTP/FS results")
        run = {
            "cache_state": cache_state,
            "users": users,
            "idle": idle,
            "typing": typing,
            "http": http_recs,
            "fs": fs_recs,
            "cpu": {
                "host_process_cpu": {
                    "boot_inclusive_ns": boot_cpu_ns,
                    "interval_user_ns": user_ns,
                    "interval_sys_ns": sys_ns,
                    "window_ns": t_idle_end - t_start,
                }
            },
        }
        return parse_run(run, expected_cache_state=cache_state,
                         expected_users=users)
    finally:
        for sess in sessions:
            try:
                sess.close()
            except Exception:
                pass
        if server is not None:
            try:
                server.shutdown()
            except Exception:
                pass
            try:
                server.server_close()
            except Exception:
                pass
        for th in (http_thread, fs_thread):
            if th is not None and th is not threading.current_thread():
                th.join(timeout=1.0)


def run_live(users_list=USERS, cache_states=CACHE_STATES,
             ops_per_user=3, http_ops=2, fs_ops=1):
    users_sel, states_sel = _normalize_selection(users_list, cache_states)
    if (not _is_seq_int(ops_per_user) or
            not 1 <= ops_per_user <= LIVE_MAX_OPS):
        raise BenchError("live ops_per_user must be 1..%d" % LIVE_MAX_OPS)
    if not _is_seq_int(http_ops) or not 1 <= http_ops <= LIVE_MAX_HTTP:
        raise BenchError("live http_ops must be 1..%d" % LIVE_MAX_HTTP)
    if not _is_seq_int(fs_ops) or not 1 <= fs_ops <= LIVE_MAX_FS:
        raise BenchError("live fs_ops must be 1..%d" % LIVE_MAX_FS)
    if "cold" in states_sel:
        # A2-3427/LIVE-01: --live cannot honestly produce a cold run. The
        # FS fixture is written with _make_fixture immediately before it
        # is traversed, so its files are already in the host page cache;
        # typing and HTTP have no cold/warm distinction at all. A real
        # eviction (fsync + posix_fadvise(DONTNEED) per fixture file)
        # would still not cover tmpfs pages or dentry/inode caches, and
        # is not implemented here. Reject cold fail-closed instead of
        # labelling page-cache-hot runs as cold; use --mock/--trace for
        # producer-labelled cold/warm separation.
        raise BenchError(
            "--live cache_state 'cold' is not controlled (fixture written "
            "immediately before traversal is page-cache hot; typing/HTTP "
            "have no cold/warm distinction); --live supports 'warm' only")

    created_parent = False
    created_paths = []
    warm_root = None
    try:
        if not SCRATCH_PARENT.exists():
            SCRATCH_PARENT.mkdir(parents=True, exist_ok=True)
            created_parent = True
        runs = []
        if "warm" in states_sel:
            warm_root = SCRATCH_PARENT / ("warm-%d" % os.getpid())
            if warm_root.exists():
                shutil.rmtree(warm_root)
            created_paths.append(warm_root)
            _make_fixture(warm_root)
            _traverse_fixture(warm_root)
        for state in states_sel:
            # Only "warm" reaches here: "cold" is rejected above (LIVE-01).
            for users in users_sel:
                runs.append(_live_run_once(state, users, warm_root,
                                           ops_per_user, http_ops, fs_ops))
        report = _report_from_parsed_runs(runs, users_sel, states_sel,
                                          mode="live",
                                          evidence_class="HOST_LIVE",
                                          target="host-live-tcp-pty-http-fs")
        return report
    finally:
        for path in created_paths:
            try:
                shutil.rmtree(path)
            except OSError:
                pass
        try:
            if SCRATCH_PARENT.exists() and not any(SCRATCH_PARENT.iterdir()):
                SCRATCH_PARENT.rmdir()
        except OSError:
            pass


def _report_from_parsed_runs(parsed_runs, users_sel, states_sel, mode,
                             evidence_class, target, provenance=None):
    state_order = {s: i for i, s in enumerate(states_sel)}
    parsed_runs.sort(key=lambda r: (state_order[r["cache_state"]],
                                    r["users"]))
    by_cache_state = {s: [] for s in states_sel}
    for run in parsed_runs:
        wl = run["workloads"]
        by_cache_state[run["cache_state"]].append({
            "users": run["users"],
            "typing_p50_s": wl["typing"]["p50_s"],
            "typing_p95_s": wl["typing"]["p95_s"],
            "typing_p99_s": wl["typing"]["p99_s"],
            "typing_fair": wl["typing"]["fairness"]["fair"],
            "http_p99_s": wl["http"]["p99_s"],
            "fs_p99_s": wl["fs"]["p99_s"],
            "cpu_interval_user_pct": run["cpu"]["interval"]["user_pct"],
            "cpu_boot_inclusive": run["cpu"]["boot_inclusive"].get(
                "real_s",
                run["cpu"]["boot_inclusive"].get(
                    "cumulative_cpu_s",
                    run["cpu"]["boot_inclusive"].get("ticks"))),
            "pass": run["pass"],
        })
    failures = [
        {
            "cache_state": r["cache_state"],
            "users": r["users"],
            "failure_count": r["failure_count"],
            "reasons": list(r["failure_reasons"]),
        }
        for r in parsed_runs if not r["pass"]
    ]
    return {
        "schema": SCHEMA,
        "mode": mode,
        "evidence_class": evidence_class,
        "target": target,
        # Validated trace provenance (null unless an EMU_TRACE trace
        # carried it); self-declared by the trace producer, not checked
        # against a card file or git. See _validate_trace_provenance.
        "provenance": provenance,
        "users": list(users_sel),
        "cache_states": list(states_sel),
        "cache_state_separation": {
            "separated": True,
            "pooled": False,
            "states": list(states_sel),
        },
        "runs": parsed_runs,
        "by_cache_state": by_cache_state,
        "failure_count": sum(r["failure_count"] for r in parsed_runs),
        "failures": failures,
        "pass": len(failures) == 0,
    }


# ---------------------------------------------------------------------------
# CLI / formatting
# ---------------------------------------------------------------------------

def _human_summary(report):
    lines = []
    lines.append("%s [%s / %s] users=%s cache_states=%s -> %s" %
                 (report["schema"], report["mode"],
                  report["evidence_class"],
                  ",".join(str(u) for u in report["users"]),
                  ",".join(report["cache_states"]),
                  "PASS" if report["pass"] else "FAIL"))
    provenance = report.get("provenance")
    if provenance:
        lines.append("  provenance[%s] emulator=%s card_image_sha256=%s "
                     "candidate_sha=%s" %
                     (provenance["schema"], provenance["emulator"],
                      provenance["card_image_sha256"],
                      provenance["candidate_sha"]))
    for run in report["runs"]:
        wl = run["workloads"]
        t = wl["typing"]
        fair = t["fairness"]
        cpu_i = run["cpu"]["interval"]
        boot = run["cpu"]["boot_inclusive"]
        lines.append(
            "  %-4s users=%d typing[n=%d p50=%s p95=%s p99=%s fair=%s] "
            "http[p99=%s bytes/s=%.2f fail=%d] fs[p99=%s bytes/s=%.2f "
            "fail=%d] cpu_interval[user=%s%% window=%ss] "
            "cpu_boot_inclusive[%s] pass=%s" %
            (run["cache_state"], run["users"], t["n"], t["p50_s"],
             t["p95_s"], t["p99_s"],
             fair["fair"] if fair["applicable"] else "n/a",
             wl["http"]["p99_s"], wl["http"]["bytes_s"],
             wl["http"]["failures"], wl["fs"]["p99_s"],
             wl["fs"]["bytes_s"], wl["fs"]["failures"],
             cpu_i.get("user_pct"),
             cpu_i.get("window_s"),
             boot.get("real_s", boot.get("cumulative_cpu_s")),
             run["pass"]))
    if report["failures"]:
        lines.append("  failures:")
        for f in report["failures"]:
            lines.append("    %s/%d: %s" %
                         (f["cache_state"], f["users"],
                          "; ".join(f["reasons"])))
    return "\n".join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="A2-2977 0/1/2/4-user workstation concurrency & "
                    "tail-latency HOST harness")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--mock", action="store_true",
                      help="deterministic offline self-test (default)")
    mode.add_argument("--trace", metavar="FILE",
                      help="score an external emulator trace JSON")
    mode.add_argument("--live", action="store_true",
                      help="bounded live HOST loopback/PTY driver")
    parser.add_argument("--json", action="store_true",
                        help="emit report JSON only")
    parser.add_argument("--users", default="0,1,2,4",
                        help="comma list selected from 0,1,2,4")
    parser.add_argument("--cache-states", default="cold,warm",
                        help="comma list selected from cold,warm")
    parser.add_argument("--live-ops-per-user", type=int, default=3,
                        help="typing operations per active user (--live)")
    parser.add_argument("--live-http-ops", type=int, default=2,
                        help="HTTP GET samples per --live run")
    parser.add_argument("--live-fs-ops", type=int, default=1,
                        help="FS traversal samples per --live run")
    args = parser.parse_args(argv)

    try:
        users_sel = _parse_user_selection(args.users)
        states_sel = _parse_cache_selection(args.cache_states)
        if args.trace is not None:
            report = run_trace(args.trace, users_sel, states_sel)
        elif args.live:
            report = run_live(users_sel, states_sel,
                              ops_per_user=args.live_ops_per_user,
                              http_ops=args.live_http_ops,
                              fs_ops=args.live_fs_ops)
        else:
            report = run_mock(users_sel, states_sel)
    except BenchError as exc:
        sys.stderr.write("bench-workstation-concurrency: error: %s\n" % exc)
        return 2

    if args.json:
        sys.stdout.write(json.dumps(report, indent=2, sort_keys=True) + "\n")
    else:
        sys.stdout.write(_human_summary(report) + "\n")
    return 0 if report["pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
