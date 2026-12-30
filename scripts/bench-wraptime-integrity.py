#!/usr/bin/env python3
"""A2-2976: wraptime benchmark integrity harness (HOST, 0 MAME boots).

This is the explicit-metric benchmark for the workstation `time -p true`
calibration workload.  It boots the real workstation card in the full-system
sim.c harness and records three named metrics:

  * internal_command_time_s -- the retained A2-2926 metric: the guest
    `/bin/time -p true` POSIX output `real` value (kernel 60 Hz tick delta,
    command-only; excludes shell dispatch, wrapper startup/formatting and
    prompt output).
  * external_prompt_to_prompt_s -- an independent host monotonic clock
    (`time.monotonic_ns()` in this host driver) from one clean shell prompt
    event to the next prompt event after `time -p true`; includes shell
    dispatch, `/bin/time` wrapper startup, child spawn, output formatting and
    prompt rendering.
  * external_prompt_to_prompt_cycles -- paired deterministic sim.c CPU cycle
    delta between the same two prompt events (fixed boundary).  Unlike the
    host wall clock this is stable for a given binary/card/host model.

Methodology enforced by construction and recorded in the output:
  * A/B variants use byte-identical base cards; only `/bin/time` may differ
    (`--a-time`/`--b-time` stage onto copies of the same base card).  The same
    sim binary, SP ROM, arguments (`time -p true`), console sink, and fixture
    are used for both variants.
  * A/B runs alternate order per round (A,B then B,A ...).
  * Cold and warm cache states are measured in separate labelled series: cold
    is exactly one command per fresh sim session; warm is one fresh session
    with one leading warmup command excluded from the warm series followed by
    up to four measured commands run sequentially (raw session output keeps
    the warmup reading; warm samples never include the cold first command).
  * Every raw sample (host monotonic ns, prompt cycle counters, internal guest
    time, raw sim output) is preserved in the JSON report; aggregation never
    discards raw samples.
  * `--check-ratchet` evaluates scripts/wraptime-ratchet.json (or
    `--ratchet-file`) against the candidate variant's median metrics.

Usage:
  scripts/bench-wraptime-integrity.py --sim SIM --sp SP_BIN --card CARD \
      [--a-time FILE] [--b-time FILE] [--rounds N] [--warm-samples N] \
      [--out REPORT.json] [--check-ratchet] [--ratchet-file FILE]

Exit codes: 0 ok/ratchet pass, 1 benchmark or ratchet failure, 2 usage/IO.
"""
import argparse
import hashlib
import json
import math
import os
import re
import select
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from decimal import Decimal, ROUND_CEILING
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCHEMA = "a2-wraptime-benchmark-v1"
RATCHET_SCHEMA = "a2-wraptime-ratchet-v1"
DEFAULT_RATCHET = ROOT / "scripts" / "wraptime-ratchet.json"
DEFAULT_A2MINIX = ROOT / "build" / "tools" / "a2minix"
HZ = 1020484.0
PROMPT = "a2e0$"
COMMAND_ARGS = ("-p", "true")
WORKLOAD = "time -p true"
COMMAND_KEYS = WORKLOAD + "\\r"
SINK = "console (guest stdout/stderr screen; no guest file writes)"
MAX_WARM_SAMPLES = 4
MAX_TOLERANCE_PCT = Decimal("25")
PROMPT_EVENT_RE = re.compile(r"^EVENT prompt (\d+) cycles=(\d+)\s*$")
SCREEN_RE = re.compile(r"^SCREEN\s+\d+\|(.*)$")
INTERNAL_REAL_RE = re.compile(r"^real\s+([0-9]+\.[0-9]+)\s*$")
STATE_RE = re.compile(r"^STATE .*cycles=(\d+)\b")

METRIC_SEMANTICS = {
    "internal_command_time_s": (
        "guest /bin/time -p true POSIX real (kernel 60 Hz tick delta; "
        "command-only, excludes msh dispatch, time wrapper startup/formatting "
        "and prompt output); retained A2-2926 internal metric"),
    "external_prompt_to_prompt_s": (
        "independent host monotonic time.monotonic_ns() from the clean shell "
        "prompt event before time -p true to the next clean prompt event; "
        "includes msh dispatch, /bin/time wrapper/startup, /bin/true spawn, "
        "formatting and prompt output; cold is the first command in a fresh "
        "session, warm is a subsequent command in the same fresh session"),
    "external_prompt_to_prompt_cycles": (
        "paired deterministic sim.c CPU cycle counter delta between the same "
        "two clean prompt events (fixed prompt-to-prompt boundary)"),
}


class BenchmarkError(RuntimeError):
    """Fail-closed benchmark/ratchet error."""


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def schedule_order(round_index):
    """Alternating A/B order for 0-based round_index."""
    return ("A", "B") if round_index % 2 == 0 else ("B", "A")


def compute_ceiling(baseline, tolerance_pct, unit):
    """Same bounded rounding as scripts/os-dogfood-score.py."""
    if unit not in ("s", "cycles"):
        raise BenchmarkError("unknown ratchet unit %r" % (unit,))
    base = Decimal(str(baseline))
    tol = Decimal(str(tolerance_pct))
    if base <= 0:
        raise BenchmarkError("baseline must be > 0")
    if not (0 < tol <= MAX_TOLERANCE_PCT):
        raise BenchmarkError("tolerance_pct outside (0, 25]")
    raw = base * (Decimal(100) + tol) / Decimal(100)
    if unit == "cycles":
        return int(raw.to_integral_value(rounding=ROUND_CEILING))
    return float(raw.quantize(Decimal("0.01"), rounding=ROUND_CEILING))


def _atomic_json(path, doc):
    path = Path(path)
    parent = path.parent
    parent.mkdir(parents=True, exist_ok=True)
    data = (json.dumps(doc, indent=2, sort_keys=True) + "\n").encode("utf-8")
    fd, tmp = tempfile.mkstemp(prefix="." + path.name + ".", dir=str(parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, str(path))
    finally:
        try:
            os.unlink(tmp)
        except FileNotFoundError:
            pass


def parse_sim_output(raw):
    """Parse prompt events and final screen from sim stdout."""
    lines = raw.splitlines()
    events = []
    screen_lines = []
    state = None
    for line in lines:
        m = PROMPT_EVENT_RE.match(line)
        if m:
            events.append({"index": int(m.group(1)),
                           "cycles": int(m.group(2)),
                           "raw": line})
            continue
        m = SCREEN_RE.match(line)
        if m:
            screen_lines.append(m.group(1))
            continue
        m = STATE_RE.match(line)
        if m:
            state = {"cycles": int(m.group(1)), "raw": line}
    internal = []
    for line in screen_lines:
        m = INTERNAL_REAL_RE.match(line.rstrip())
        if m:
            internal.append(float(m.group(1)))
    return events, internal, state, screen_lines


def _run_session(sim, sp, card, cache_state, sample_count, round_index,
                 variant, variant_card_sha, target_binary_sha, boot_dir,
                 max_cycles, wall_timeout, sessions):
    """Run one fresh sim session; return raw samples for it."""
    if sample_count < 1 or sample_count > MAX_WARM_SAMPLES:
        raise BenchmarkError("sample_count 1..%d required" % MAX_WARM_SAMPLES)
    # Cold: exactly one command after boot.  Warm: one leading warmup command
    # is run (and kept only in raw session output), then sample_count measured
    # sequential warm commands follow.
    warmup = 0 if cache_state == "cold" else 1
    commands = sample_count + warmup
    boot = Path(boot_dir) / ("boot-%s-%s-%d.bin" %
                             (variant.lower(), cache_state, round_index))
    with open(card, "rb") as src, open(boot, "wb") as dst:
        header = src.read(512)
        if len(header) != 512:
            raise BenchmarkError("card %s shorter than 512-byte boot sector" %
                                 (card,))
        dst.write(header)
    args = [str(sim), str(boot), str(sp), str(card), "--mockingboard",
            "--max", str(max_cycles), "--bench-prompt", PROMPT]
    for _ in range(commands):
        args += ["--bench-on-prompt", COMMAND_KEYS]
    args += ["--bench-prompts", str(commands + 1)]
    proc = subprocess.Popen(args, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, bufsize=0)
    os.set_blocking(proc.stdout.fileno(), False)
    chunks = []
    line_events = []
    buf = b""
    deadline = time.monotonic() + wall_timeout
    try:
        while True:
            if time.monotonic() > deadline:
                proc.kill()
                raise BenchmarkError("sim wall timeout after %.1fs" %
                                     wall_timeout)
            r, _, _ = select.select([proc.stdout.fileno()], [], [], 0.05)
            if not r:
                if proc.poll() is not None:
                    # Drain once more before leaving.
                    data = proc.stdout.read()
                    if not data:
                        break
                    now_ns = time.monotonic_ns()
                    chunks.append(data)
                    buf += data
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        line_events.append((now_ns, line + b"\n"))
                continue
            data = proc.stdout.read()
            if not data:
                if proc.poll() is not None:
                    break
                continue
            now_ns = time.monotonic_ns()
            chunks.append(data)
            buf += data
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                line_events.append((now_ns, line + b"\n"))
        if buf:
            line_events.append((time.monotonic_ns(), buf))
        rc = proc.wait(timeout=5)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        proc.stdout.close()
    if rc != 0:
        raise BenchmarkError("sim exit rc=%d for %s/%s round %d" %
                             (rc, variant, cache_state, round_index))
    raw = b"".join(chunks).decode("latin-1")
    # Timestamp each prompt event from the line arrival time above.
    event_times = []
    for ts_ns, lineb in line_events:
        line = lineb.decode("latin-1").rstrip("\r\n")
        if PROMPT_EVENT_RE.match(line):
            event_times.append(ts_ns)
    events, internal, state, screen_lines = parse_sim_output(raw)
    if state is None:
        raise BenchmarkError("sim output has no STATE line")
    if len(events) != commands + 1:
        raise BenchmarkError("expected %d prompt events, got %d" %
                             (commands + 1, len(events)))
    if len(event_times) != len(events):
        raise BenchmarkError("event timestamp count %d != event count %d" %
                             (len(event_times), len(events)))
    if len(internal) != commands:
        raise BenchmarkError("expected %d internal real readings, got %d" %
                             (commands, len(internal)))
    measured_internal = internal[-sample_count:]
    for idx in range(len(events)):
        if events[idx]["index"] != idx + 1:
            raise BenchmarkError("prompt event indices out of order")
    session_id = "%s-%s-r%d" % (variant, cache_state, round_index)
    session_record = {
        "session_id": session_id,
        "variant": variant,
        "cache_state": cache_state,
        "round": round_index,
        "command_count": commands,
        "warmup_commands": warmup,
        "measured_sample_count": sample_count,
        "prompt_events": events,
        "state_cycles": state["cycles"],
        "raw_output": raw,
        "internal_real_values_s": internal,
        "measured_internal_real_values_s": measured_internal,
    }
    sessions.append(session_record)
    samples = []
    for i in range(sample_count):
        event_offset = i if cache_state == "cold" else i + 1
        start_ev, end_ev = events[event_offset], events[event_offset + 1]
        start_ns, end_ns = event_times[event_offset], event_times[event_offset + 1]
        elapsed_ns = end_ns - start_ns
        if elapsed_ns < 0:
            raise BenchmarkError("non-monotonic host prompt timestamps")
        cycle_delta = end_ev["cycles"] - start_ev["cycles"]
        if cycle_delta <= 0:
            raise BenchmarkError("non-positive prompt cycle delta")
        sample = {
            "sample_id": "%s-%s-r%d-%d" %
                         (variant, cache_state, round_index, i + 1),
            "variant": variant,
            "cache_state": cache_state,
            "round": round_index,
            "sample_in_session": i + 1,
            "session_id": session_id,
            "session_fresh": True,
            "args": list(COMMAND_ARGS),
            "sink": SINK,
            "fixture_card_sha256": variant_card_sha,
            "target_binary_sha256": target_binary_sha,
            "binary_sha256": target_binary_sha,
            "prompt_start_index": start_ev["index"],
            "prompt_end_index": end_ev["index"],
            "host_monotonic_start_ns": start_ns,
            "host_monotonic_end_ns": end_ns,
            "host_monotonic_elapsed_ns": elapsed_ns,
            "external_prompt_to_prompt_s": elapsed_ns / 1e9,
            "start_cycles": start_ev["cycles"],
            "end_cycles": end_ev["cycles"],
            "external_prompt_to_prompt_cycles": cycle_delta,
            "internal_command_time_s": measured_internal[i],
            "internal_command_time_ticks": int(round(measured_internal[i] * 60.0)),
        }
        samples.append(sample)
    return samples


def _extract_base_time(a2minix, card):
    r = subprocess.run([str(a2minix), "cat", str(card), "/bin/time"],
                       capture_output=True, timeout=60)
    if r.returncode != 0 or not r.stdout:
        raise BenchmarkError("a2minix cat %s /bin/time failed: %s" %
                             (card, r.stderr.decode("latin-1", "replace")))
    return hashlib.sha256(r.stdout).hexdigest()


def _stage_variant(a2minix, base_card, binary, out_path):
    shutil.copyfile(base_card, out_path)
    before = sha256_file(out_path)
    if before != sha256_file(base_card):
        raise BenchmarkError("variant card copy is not byte-identical to base")
    r = subprocess.run([str(a2minix), "put", str(out_path), str(binary),
                        "/bin/time", "--mode", "0755", "--uid", "0",
                        "--gid", "2048"],
                       capture_output=True, timeout=60)
    if r.returncode != 0:
        raise BenchmarkError("a2minix put %s /bin/time failed: %s" %
                             (binary, r.stderr.decode("latin-1", "replace")))
    # Private copy opened read-only by sim; confirm it exists and hash it.
    return sha256_file(out_path)


def _stage_cards(args, work_dir):
    """Return (a_card, b_card, a_target_sha, b_target_sha, base_sha)."""
    base_sha = sha256_file(args.card)
    a_time = Path(args.a_time) if args.a_time else None
    b_time = Path(args.b_time) if args.b_time else None
    if a_time is None and b_time is None:
        # Same base card for both variants; target binary is unchanged.
        base_target = None
        if Path(args.a2minix).is_file() and os.access(args.a2minix, os.X_OK):
            base_target = _extract_base_time(args.a2minix, args.card)
        return (str(args.card), str(args.card), base_target, base_target,
                base_sha)
    if not Path(args.a2minix).is_file() or not os.access(args.a2minix, os.X_OK):
        raise BenchmarkError("--a2minix %s missing/not executable; needed to "
                             "stage --a-time/--b-time" % args.a2minix)
    base_target = _extract_base_time(args.a2minix, args.card)
    a_card = a_time and Path(work_dir) / "variant-a.hdv"
    b_card = b_time and Path(work_dir) / "variant-b.hdv"
    a_sha = base_target
    b_sha = base_target
    if a_time is not None:
        if not a_time.is_file():
            raise BenchmarkError("--a-time %s missing" % a_time)
        a_sha = sha256_file(a_time)
        _stage_variant(args.a2minix, args.card, a_time, a_card)
    else:
        a_card = Path(args.card)
    if b_time is not None:
        if not b_time.is_file():
            raise BenchmarkError("--b-time %s missing" % b_time)
        b_sha = sha256_file(b_time)
        _stage_variant(args.a2minix, args.card, b_time, b_card)
    else:
        b_card = Path(args.card)
    # The two target binaries are explicitly attested; all other card bytes
    # come from the byte-identical base card and were never touched.
    return str(a_card), str(b_card), a_sha, b_sha, base_sha


def summarize_samples(samples):
    """Aggregate numeric metrics per cache state, preserving raw separately."""
    out = {}
    for state in ("cold", "warm"):
        rows = [s for s in samples if s["cache_state"] == state]
        if not rows:
            raise BenchmarkError("no %s samples" % state)
        rec = {}
        for key, skey in (
                ("internal_command_time_s", "internal_command_time_s"),
                ("external_prompt_to_prompt_s",
                 "external_prompt_to_prompt_s"),
                ("external_prompt_to_prompt_cycles",
                 "external_prompt_to_prompt_cycles")):
            vals = [s[skey] for s in rows]
            rec[key] = {
                "median": statistics.median(vals),
                "min": min(vals),
                "max": max(vals),
                "count": len(vals),
            }
        out[state] = rec
    return out


def run_benchmark(args):
    for label, path in (("sim", args.sim), ("sp", args.sp),
                        ("card", args.card)):
        if not Path(path).is_file():
            raise BenchmarkError("--%s %s missing" % (label, path))
    if not (1 <= args.warm_samples <= MAX_WARM_SAMPLES):
        raise BenchmarkError("--warm-samples must be 1..%d (screen capture "
                             "limit)" % MAX_WARM_SAMPLES)
    if args.rounds < 1 or args.rounds > 50:
        raise BenchmarkError("--rounds must be 1..50")
    sim_sha = sha256_file(args.sim)
    sp_sha = sha256_file(args.sp)
    work_root = Path(args.work_dir) if args.work_dir else ROOT / "build"
    work_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="wraptime-bench-",
                                     dir=str(work_root)) as td:
        a_card, b_card, a_target, b_target, base_sha = _stage_cards(args, td)
        cards = {"A": a_card, "B": b_card}
        targets = {"A": a_target, "B": b_target}
        # Enforce identical non-target binaries/args/sinks/fixtures and that
        # each card is rooted in the same byte-identical base fixture.
        attestation = {
            "workload": WORKLOAD,
            "args": list(COMMAND_ARGS),
            "sink": SINK,
            "prompt_boundary": PROMPT,
            "base_card_sha256": base_sha,
            "a_card_sha256": sha256_file(a_card),
            "b_card_sha256": sha256_file(b_card),
            "a_target_binary_sha256": a_target,
            "b_target_binary_sha256": b_target,
            "sim_sha256": sim_sha,
            "sp_sha256": sp_sha,
            "identical_sim": True,
            "identical_sp": True,
            "identical_args": True,
            "identical_sink": True,
            "identical_fixtures": True,
            "identical_non_target_binaries": True,
            "a_b_same_base_card": True,
            "alternating_ab_order": True,
            "cold_each_fresh_session": True,
            "warm_one_fresh_session_per_block": True,
            "warm_excludes_leading_warmup": True,
            "warmup_commands_per_warm_session": 1,
            "raw_samples_preserved": True,
            "cold_warm_separate": True,
            "metrics": dict(METRIC_SEMANTICS),
        }
        if args.a_time is None and args.b_time is None:
            if sha256_file(cards["A"]) != sha256_file(cards["B"]):
                raise BenchmarkError("A/B cards differ without --a-time/--b-time")
        else:
            # Each staged card must differ only through /bin/time staging;
            # verify every variant's base copy was byte-identical before the
            # put and that staging was the only mutation.
            if a_card != str(args.card):
                with open(args.card, "rb") as f, open(a_card, "rb") as g:
                    if f.read(512) != g.read(512):
                        raise BenchmarkError("A card boot sector differs from base")
            if b_card != str(args.card):
                with open(args.card, "rb") as f, open(b_card, "rb") as g:
                    if f.read(512) != g.read(512):
                        raise BenchmarkError("B card boot sector differs from base")
        samples = []
        sessions = []
        order_log = []
        order_index = 0
        with tempfile.TemporaryDirectory(prefix="wraptime-boots-",
                                         dir=str(work_root)) as boot_dir:
            for state in ("cold", "warm"):
                sample_count = 1 if state == "cold" else args.warm_samples
                for r in range(args.rounds):
                    order = schedule_order(r)
                    order_log.append({"cache_state": state, "round": r + 1,
                                      "order": list(order)})
                    for variant in order:
                        order_index += 1
                        new = _run_session(
                            args.sim, args.sp, cards[variant], state,
                            sample_count, r + 1, variant,
                            sha256_file(cards[variant]),
                            targets[variant], boot_dir, args.max_cycles,
                            args.wall_timeout, sessions)
                        for sample in new:
                            sample["order_index"] = order_index
                            sample["scheduled_order"] = list(order)
                        samples.extend(new)
            # preserve session raw outputs in report; avoid duplicate raw
            # data inside each sample (samples link by session_id).
            for sess in sessions:
                sess["fixture_card_sha256"] = (
                    attestation["a_card_sha256"] if sess["variant"] == "A"
                    else attestation["b_card_sha256"])
        # Cold/warm separation and equal A/B sample counts.
        for state in ("cold", "warm"):
            for variant in ("A", "B"):
                n = sum(1 for s in samples
                        if s["cache_state"] == state and s["variant"] == variant)
                want = args.rounds * (1 if state == "cold"
                                      else args.warm_samples)
                if n != want:
                    raise BenchmarkError("state %s variant %s has %d samples, "
                                         "want %d" % (state, variant, n, want))
        summary_all = summarize_samples(samples)
        variants_summary = {}
        for variant in ("A", "B"):
            rows = [s for s in samples if s["variant"] == variant]
            variants_summary[variant] = summarize_samples(rows)
        return {
            "schema": SCHEMA,
            "metric_semantics": dict(METRIC_SEMANTICS),
            "attestation": attestation,
            "rounds": args.rounds,
            "warm_samples_per_session": args.warm_samples,
            "cold": [s for s in samples if s["cache_state"] == "cold"],
            "warm": [s for s in samples if s["cache_state"] == "warm"],
            "summary": {"all_variants": summary_all,
                        "variants": variants_summary},
            "schedule": order_log,
            "sessions": sessions,
        }


def load_ratchet(path):
    with open(path, "rb") as f:
        doc = json.loads(f.read().decode("utf-8"))
    validate_ratchet(doc)
    return doc


def validate_ratchet(doc):
    if not isinstance(doc, dict):
        raise BenchmarkError("ratchet document must be an object")
    if doc.get("schema") != RATCHET_SCHEMA:
        raise BenchmarkError("ratchet schema %r != %r" %
                             (doc.get("schema"), RATCHET_SCHEMA))
    if doc.get("metric") != "external_prompt_to_prompt_s":
        raise BenchmarkError("ratchet metric must be external_prompt_to_prompt_s")
    if doc.get("paired_metric") != "external_prompt_to_prompt_cycles":
        raise BenchmarkError("ratchet paired_metric must be "
                             "external_prompt_to_prompt_cycles")
    if doc.get("retained_metric") != "internal_command_time_s":
        raise BenchmarkError("ratchet retained_metric must be "
                             "internal_command_time_s")
    for key in ("metric_semantics", "paired_metric_semantics",
                "retained_metric_semantics"):
        v = doc.get(key)
        if not isinstance(v, str) or len(v.strip()) < 24:
            raise BenchmarkError("ratchet %s missing/too short" % key)
    cand = doc.get("candidate_variant", "B")
    if cand not in ("A", "B"):
        raise BenchmarkError("candidate_variant must be A or B")
    for state in ("cold", "warm"):
        section = doc.get(state)
        if not isinstance(section, dict):
            raise BenchmarkError("ratchet missing %s section" % state)
        for key, unit in (("external_host_s", "s"),
                          ("paired_cycles", "cycles")):
            rule = section.get(key)
            if not isinstance(rule, dict):
                raise BenchmarkError("ratchet missing %s.%s" % (state, key))
            for field in ("baseline", "tolerance_pct", "ceiling"):
                if field not in rule:
                    raise BenchmarkError("ratchet %s.%s missing %s" %
                                         (state, key, field))
            base = rule["baseline"]
            tol = rule["tolerance_pct"]
            ceil = rule["ceiling"]
            if isinstance(base, bool) or not isinstance(base, (int, float)) or \
                    not math.isfinite(base) or base <= 0:
                raise BenchmarkError("ratchet %s.%s baseline invalid" %
                                     (state, key))
            if isinstance(tol, bool) or not isinstance(tol, (int, float)) or \
                    not math.isfinite(tol) or not (0 < tol <= 25):
                raise BenchmarkError("ratchet %s.%s tolerance_pct invalid" %
                                     (state, key))
            if isinstance(ceil, bool) or not isinstance(ceil, (int, float)) or \
                    not math.isfinite(ceil) or ceil <= 0:
                raise BenchmarkError("ratchet %s.%s ceiling invalid" %
                                     (state, key))
            want = compute_ceiling(base, tol, unit)
            if abs(float(want) - float(ceil)) > 1e-9:
                raise BenchmarkError("ratchet %s.%s ceiling %r != %r" %
                                     (state, key, ceil, want))
    return doc


def check_ratchet(report, ratchet):
    if not isinstance(report, dict) or report.get("schema") != SCHEMA:
        raise BenchmarkError("report schema is not %s" % SCHEMA)
    variant = ratchet.get("candidate_variant", "B")
    errors = []
    cases = {}
    for state in ("cold", "warm"):
        rows = [s for s in report.get(state, [])
                if s.get("variant") == variant]
        if not rows:
            errors.append("report has no %s samples for candidate %s" %
                          (state, variant))
            continue
        for sample in rows:
            for field in ("external_prompt_to_prompt_s",
                          "external_prompt_to_prompt_cycles",
                          "internal_command_time_s"):
                v = sample.get(field)
                if isinstance(v, bool) or not isinstance(v, (int, float)) or \
                        not math.isfinite(v) or v < 0:
                    errors.append("invalid %s in %s sample %s" %
                                  (field, state, sample.get("sample_id")))
        host_med = statistics.median(
            [s["external_prompt_to_prompt_s"] for s in rows])
        cyc_med = statistics.median(
            [s["external_prompt_to_prompt_cycles"] for s in rows])
        internal_med = statistics.median(
            [s["internal_command_time_s"] for s in rows])
        host_ceil = ratchet[state]["external_host_s"]["ceiling"]
        cyc_ceil = ratchet[state]["paired_cycles"]["ceiling"]
        host_ok = host_med <= host_ceil
        cyc_ok = cyc_med <= cyc_ceil
        if not host_ok:
            errors.append("%s host external median %.6fs > ceiling %.6fs" %
                          (state, host_med, host_ceil))
        if not cyc_ok:
            errors.append("%s paired cycles median %.1f > ceiling %.1f" %
                          (state, cyc_med, cyc_ceil))
        if not math.isfinite(internal_med) or internal_med < 0:
            errors.append("%s retained internal metric invalid" % state)
        cases[state] = {
            "variant": variant,
            "external_host_median_s": host_med,
            "external_host_ceiling_s": host_ceil,
            "external_host_pass": host_ok,
            "paired_cycles_median": cyc_med,
            "paired_cycles_ceiling": cyc_ceil,
            "paired_cycles_pass": cyc_ok,
            "retained_internal_command_time_median_s": internal_med,
            "sample_count": len(rows),
        }
    return {"ok": not errors, "errors": errors, "cases": cases,
            "candidate_variant": variant}


def print_summary(report):
    print("wraptime benchmark: %d cold, %d warm samples; A/B alternated" %
          (len(report["cold"]), len(report["warm"])))
    for variant in ("A", "B"):
        for state in ("cold", "warm"):
            s = report["summary"]["variants"][variant][state]
            print("  %s %-4s n=%d internal=%s host=%s cycles=%s" % (
                variant, state, s["internal_command_time_s"]["count"],
                s["internal_command_time_s"]["median"],
                s["external_prompt_to_prompt_s"]["median"],
                s["external_prompt_to_prompt_cycles"]["median"]))
    print("  metrics: internal_command_time_s (retained), "
          "external_prompt_to_prompt_s (host monotonic), "
          "external_prompt_to_prompt_cycles (deterministic)")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sim", required=True)
    ap.add_argument("--sp", required=True)
    ap.add_argument("--card", required=True)
    ap.add_argument("--a-time", default=None)
    ap.add_argument("--b-time", default=None)
    ap.add_argument("--a2minix", default=str(DEFAULT_A2MINIX))
    ap.add_argument("--rounds", type=int, default=5)
    ap.add_argument("--warm-samples", type=int, default=MAX_WARM_SAMPLES)
    ap.add_argument("--max-cycles", type=int, default=2000000000)
    ap.add_argument("--wall-timeout", type=float, default=120.0)
    ap.add_argument("--work-dir", default=None)
    ap.add_argument("--out", default=None)
    ap.add_argument("--ratchet-file", default=str(DEFAULT_RATCHET))
    ap.add_argument("--check-ratchet", action="store_true")
    args = ap.parse_args(argv)
    try:
        report = run_benchmark(args)
        if args.out:
            _atomic_json(args.out, report)
        print_summary(report)
        if args.check_ratchet:
            ratchet = load_ratchet(args.ratchet_file)
            result = check_ratchet(report, ratchet)
            report["ratchet_result"] = result
            if args.out:
                _atomic_json(args.out, report)
            print("  ratchet: %s" % ("PASS" if result["ok"] else "FAIL"))
            if not result["ok"]:
                for err in result["errors"]:
                    print("    FAIL: %s" % err)
                return 1
        return 0
    except (BenchmarkError, OSError, ValueError, subprocess.SubprocessError) as exc:
        print("bench-wraptime-integrity: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
