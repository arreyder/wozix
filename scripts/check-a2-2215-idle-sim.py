#!/usr/bin/env python3
"""check-a2-2215-idle-sim.py -- A2-2215 quiescent-idle CPU gate (HOST/sim).

The P0 defect: on an idle workstation the daemons (inetd, on the chip
socket) woke every tick and re-polled the W5100 listener; each wake
re-entered SYS_POLL/net_poll and cost thousands of guest cycles.  On the
real A2FPGA/W5100 bench that starved the console (96% us, `ls /bin`
23.83 -> 35.73 s).

This gate boots the direct workstation card in the vrEmu6502 full-system
sim with a W5100 (so inetd runs), lets the machine sit at a clean prompt
for a bounded window, and measures the two quantities that moved:

  * bank-qualified cycle occupancy (sim --profile): the share of guest
    cycles spent in the idle process (IDLE_PROC $A2AE..$A2CE, context u);
  * the SYS_POLL rate (--count poll=k:407E), i.e. how often a daemon
    wakes to do nothing.

A 60 Hz no-op poll loop is FAIL even if the tick-sampling `uptime`
accounting happens to report idle: the accounting samples K_CURPID at
the tick, while the wake work runs after the sample, and ticks taken in
main context (the shim) are not counted at all.  Cycle occupancy is the
trustworthy measure.

usage: check-a2-2215-idle-sim.py --sim SIM --sp SP.BIN --image CARD.HDV
        [--listing LISTING] [--out DIR] [--window CYCLES]
        [--idle-floor F] [--poll-max R] [--json FILE] [--keep]

Kernel symbols are resolved from the direct-kernel Merlin listing (A2-2370):
the A2-2218 +5-byte MAIN_IRQ_SHIM fix shifted IDLE_PROC ($A2AE->$A2B3)
and POLL_SYSCALL ($407E->$4083), so hard-coded addresses silently
misclassified occupancy and counted zero polls.  Missing/malformed symbols
fail closed (exit 2), never PASS or SKIP.

Exit 0 = PASS, 1 = FAIL, 2 = usage/setup error.
"""
import argparse
import collections
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2_typist  # noqa: E402  (scripts/, A2-2444)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_LISTING = os.path.join(ROOT, "build", "direct", "maux", "build",
                               "MAUXPLAY.SYSTEM_Output.txt")
BOOT_TICKS = 60                         # guest timer ticks per second


def parse_idle_symbols(path):
    """Resolve IDLE_PROC range, POLL_SYSCALL and TIMER_ISR_MB from listing."""
    try:
        with open(path, errors="replace") as f:
            text = f.read()
    except OSError as e:
        raise ValueError("cannot read listing %s: %s" % (path, e))
    sym = {}
    for m in re.finditer(
            r"(?m)^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*\$([0-9A-Fa-f]{4})\s*$",
            text):
        sym.setdefault(m.group(1), int(m.group(2), 16))
    for name in ("IDLE_PROC", "POLL_SYSCALL", "TIMER_ISR_MB"):
        if name not in sym:
            raise ValueError("%s not in listing %s" % (name, path))
    m = re.search(
        r"(?m)^\s*IDLE_PROC_LEN\s*=\s*([A-Za-z_]\w*)\s*-\s*(IDLE_PROC)\s*$",
        text)
    if not m or m.group(1) not in sym:
        raise ValueError("IDLE_PROC_LEN bounds not in listing %s" % path)
    lo, hi = sym["IDLE_PROC"], sym[m.group(1)]
    if not (lo < hi <= lo + 64):
        raise ValueError("bad IDLE_PROC range $%04X-$%04X in %s" % (lo, hi, path))
    return {
        "IDLE_PROC": lo,
        "IDLE_PROC_END": hi,
        "POLL_SYSCALL": sym["POLL_SYSCALL"],
        "TIMER_ISR_MB": sym["TIMER_ISR_MB"],
        "poll_addr": "%04X" % sym["POLL_SYSCALL"],
        # TIMER_ISR_MB's ticked instruction (old literal 2C06 = 2C03 + 3).
        "mb_addr": "%04X" % (sym["TIMER_ISR_MB"] + 3),
    }


def user_args(args):
    """A2-2430: N idle interactive users beyond the console.  User 1 is a
    telnet session on port 23 (inetd relays one session at a time, so a
    second telnet client would only queue); users 2..N are `msh -i` shells
    on /dev/tty2../dev/ttyN.  Each runs one command and then sits at its
    prompt for the whole window, blocked in read()."""
    sim, keys = [], []
    if args.users >= 1:
        # A2-2444: user 1 is the sim's paced telnet typist -- it types its
        # command and ~60 keystrokes of ordinary typing at the prompt, and the
        # sim times every keystroke to its echo (p50/p95/p99 below).
        req = os.path.join(args.out, "user1.keys")
        # It waits 70 s after its first command (QUIET x7) so the tty shells
        # have loaded: this samples typing on a settled system; contention
        # with a concurrent exec is the matrix's fairness case.  A2-2490:
        # 40 s was not enough -- the console spawns the tty shells ~6-12 s
        # after the telnet command, and their loads overlapped the first
        # sample line, so the users=4 p95 sampled exec contention and moved
        # with any kernel byte shift (350/424/462 ms).  At x7 the timed keys
        # start ~60 s after the last spawn and end ~15 s before the ps step.
        args.user1_keys = (b"echo A2-2430-U1\r" + a2_typist.QUIET * 7 +
                           b"".join(a2_typist.SAMPLE_LINES))
        with open(req, "wb") as f:
            f.write(args.user1_keys)
        args.user1_res = os.path.join(args.out, "user1.res")
        sim += ["--w5100-net", "--w5100-type", "23", req, args.user1_res]
    for k in range(2, args.users + 1):
        keys.append("msh -i </dev/tty%d >/dev/tty%d 2>&1 &\\r" % (k, k))
    return sim, keys


def run_sim(args):
    extra, keys = user_args(args)
    if args.users >= 1 and not keys:
        keys = ["echo A2-2430-USERS\\r"]       # a prompt-triggered first key
    # (trigger, keys) pairs: the first waits for the prompt, the rest
    # follow 3 M cycles apart
    steps = [("a2e0$" if i == 0 else "+3000000", k) for i, k in enumerate(keys)]
    if args.users >= 1:
        # The measured window opens when the last key leaves the keyboard
        # latch, and typeahead leaves it at once -- so hold the last keys
        # back in sim cycles (not a guest `sleep`) until every user has
        # connected/loaded and sits at its prompt, and prove it with ps
        # before the window opens.
        steps.append(("+%d" % (args.user_settle * 1020484), "ps\\r"))
        steps.append(("+10000000", "echo A2-2215-IDLE\\r"))
    else:
        steps.append(("a2e0$", "echo A2-2215-IDLE\\r"))
    on = []
    for trig, k in steps:
        on += ["--on", trig, k]
    cmd = [args.sim, args.boot, args.sp, args.image,
           "--mockingboard", "--w5100", "3", "03", "1234"] + extra + [
           "--settle", "1000000", "--max", str(args.window),
           "--count", "poll=k:" + args.symbols["poll_addr"],
           "--count", "mb=k:" + args.symbols["mb_addr"],
           "--profile", args.prof] + on
    with open(args.runlog, "w") as lg:
        p = subprocess.run(cmd, stdout=lg, stderr=subprocess.STDOUT,
                           timeout=args.timeout)
    return p.returncode


def read_counts(path):
    counts = {}
    if os.path.exists(path):
        for line in open(path, errors="replace"):
            m = re.match(r"^COUNT (\S+) (\d+)$", line.strip())
            if m:
                counts[m.group(1)] = int(m.group(2))
    return counts


def occupancy(prof_path, idle_lo, idle_hi):
    tot = collections.Counter()
    idle = 0
    if not os.path.exists(prof_path):
        return None
    with open(prof_path, errors="replace") as f:
        for line in f:
            fields = line.split()
            if len(fields) != 3:
                continue
            ctx, pc, cyc = fields[0], int(fields[1], 16), int(fields[2])
            tot[ctx] += cyc
            if ctx == "u" and idle_lo <= pc < idle_hi:
                idle += cyc
    total = sum(tot.values())
    return {"total": total, "idle": idle, "by_context": dict(tot)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", required=True)
    ap.add_argument("--sp", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--listing", default=DEFAULT_LISTING,
                    help="direct-kernel Merlin listing with kernel symbols")
    ap.add_argument("--out", default=".")
    ap.add_argument("--window", type=int, default=None,
                    help="sim cycles (default 190M: boot ~55M + ~120 s idle; "
                         "with users, 250M + the settle time)")
    ap.add_argument("--idle-floor", type=float, default=0.85)
    ap.add_argument("--poll-max", type=float, default=20.0,
                    help="max SYS_POLL per guest second")
    ap.add_argument("--json", default=None)
    ap.add_argument("--users", type=int, default=0, choices=range(0, 5),
                    help="idle interactive users beyond the console (A2-2430)")
    ap.add_argument("--user-settle", type=int, default=90,
                    help="guest seconds the users get to reach their prompts")
    # A2-2444 keystroke->echo limits (telnet user 1, guest ms).  Base A2-2430
    # head measures 117/326/617 ms (the p99 keys land on the console's own
    # exec of its next command); the session chip check is 100 ms.
    ap.add_argument("--p50-max", type=float, default=250.0)
    ap.add_argument("--p95-max", type=float, default=450.0)
    ap.add_argument("--p99-max", type=float, default=800.0)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--timeout", type=int, default=900)
    args = ap.parse_args()
    if args.window is None:
        args.window = 190_000_000 if args.users == 0 else \
            250_000_000 + args.user_settle * 1020484

    if not os.path.exists(args.sim) or not os.path.exists(args.image):
        print("check-a2-2215-idle: missing sim or image", file=sys.stderr)
        return 2
    if not os.path.exists(args.listing):
        print("check-a2-2215-idle: missing listing: %s" % args.listing,
              file=sys.stderr)
        return 2
    try:
        args.symbols = parse_idle_symbols(args.listing)
    except ValueError as e:
        print("check-a2-2215-idle: %s" % e, file=sys.stderr)
        return 2

    os.makedirs(args.out, exist_ok=True)
    # boot sector: the sim's positional boot image is the first 512 B
    args.boot = os.path.join(args.out, "idle.boot")
    with open(args.image, "rb") as f:
        first = f.read(512)
    with open(args.boot, "wb") as f:
        f.write(first)
    args.prof = os.path.join(args.out, "idle.prof")
    args.runlog = os.path.join(args.out, "idle.run")

    rc = run_sim(args)
    counts = read_counts(args.runlog)
    occ = occupancy(args.prof, args.symbols["IDLE_PROC"],
                    args.symbols["IDLE_PROC_END"])

    if rc != 0 or not occ or not counts.get("mb"):
        print("check-a2-2215-idle: sim failed (rc=%d counts=%s)" % (rc, counts),
              file=sys.stderr)
        return 2

    if args.users >= 1:
        try:
            with open(args.user1_res, "rb") as f:
                got = f.read()
        except OSError:
            got = b""
        closed = re.search(r"(?m)^W5HTTP 0 .*close=([1-9]\d*)",
                           open(args.runlog, errors="replace").read())
        # SKIP != PASS: a user that never arrived, or left, is a setup error
        if b"\r\nA2-2430-U1\r\n" not in got or closed:
            print("check-a2-2215-idle: telnet user 1 not idle at its prompt "
                  "(%d B, closed=%s)" % (len(got), bool(closed)), file=sys.stderr)
            return 2
        # A2-2444: keystroke-to-echo latency.  SKIP != PASS: a typist that
        # did not finish, a key with no echo, or too few samples is a setup
        # error, never a pass.
        typ = a2_typist.parse_w5type(open(args.runlog, errors="replace").read()).get(0)
        want = len(a2_typist.timed_keys(args.user1_keys))
        if not typ or typ["sent"] != typ["keys"] or len(typ["lat"]) != want:
            print("check-a2-2215-idle: telnet typist incomplete (%s, want %d timed keys)"
                  % (typ and {k: typ[k] for k in ("keys", "sent", "timeouts")}, want),
                  file=sys.stderr)
            return 2
        args.latency = a2_typist.latency_stats(typ["lat"])
        if not args.latency or args.latency["timeouts"] or args.latency["n"] < 50:
            print("check-a2-2215-idle: keystroke latency unmeasured (%s)" % args.latency,
                  file=sys.stderr)
            return 2
        tail = b"".join(a2_typist.SAMPLE_LINES[-1:])[5:-1]
        if b"\r\n" + tail + b"\r\n" not in got:
            print("check-a2-2215-idle: typist's last command has no output",
                  file=sys.stderr)
            return 2

    if args.users >= 2:
        screen = [l for l in open(args.runlog, errors="replace")
                  if l.startswith("SCREEN")]
        ttys = sum(1 for l in screen if re.search(r"\bmsh -i\b", l)
                   and "</dev/tty" not in l)
        if ttys < args.users - 1:
            print("check-a2-2215-idle: ps shows %d of %d tty shells"
                  % (ttys, args.users - 1), file=sys.stderr)
            return 2

    mb = counts["mb"]
    window_s = mb / float(BOOT_TICKS)          # guest seconds since last keys
    poll = counts.get("poll", 0)
    poll_rate = poll / window_s if window_s else 0.0
    idle_frac = occ["idle"] / float(occ["total"]) if occ["total"] else 0.0
    by = occ["by_context"]
    kern_frac = by.get("k", 0) / float(occ["total"]) if occ["total"] else 0.0

    ok_idle = idle_frac >= args.idle_floor
    ok_poll = poll_rate <= args.poll_max
    lat = getattr(args, "latency", None)
    ok_lat = lat is None or (lat["p50_ms"] <= args.p50_max and
                             lat["p95_ms"] <= args.p95_max and
                             lat["p99_ms"] <= args.p99_max)
    verdict = "PASS" if (ok_idle and ok_poll and ok_lat) else "FAIL"

    res = {
        "image": os.path.abspath(args.image),
        "listing": os.path.abspath(args.listing),
        "symbols": {
            "IDLE_PROC": "$%04X" % args.symbols["IDLE_PROC"],
            "IDLE_PROC_END": "$%04X" % args.symbols["IDLE_PROC_END"],
            "POLL_SYSCALL": "$%04X" % args.symbols["POLL_SYSCALL"],
            "TIMER_ISR_MB": "$%04X" % args.symbols["TIMER_ISR_MB"],
        },
        "users": args.users,
        "window_guest_s": round(window_s, 1),
        "cycles": occ["total"],
        "idle_cycles": occ["idle"],
        "idle_fraction": round(idle_frac, 4),
        "kernel_fraction": round(kern_frac, 4),
        "by_context": by,
        "sys_poll": poll,
        "sys_poll_per_s": round(poll_rate, 1),
        "keystroke_latency": lat,
        "latency_max_ms": {"p50": args.p50_max, "p95": args.p95_max, "p99": args.p99_max},
        "idle_floor": args.idle_floor,
        "poll_max": args.poll_max,
        "verdict": verdict,
    }
    if args.json:
        with open(args.json, "w") as f:
            json.dump(res, f, indent=2, sort_keys=True)
    print("check-a2-2215-idle: users %d  window %.0f s  cycles %d" %
          (args.users, window_s, occ["total"]))
    print("  symbols: IDLE_PROC $%04X-$%04X  POLL_SYSCALL $%04X  TIMER_ISR_MB $%04X" %
          (args.symbols["IDLE_PROC"], args.symbols["IDLE_PROC_END"],
           args.symbols["POLL_SYSCALL"], args.symbols["TIMER_ISR_MB"]))
    print("  occupancy: idle %.1f%%  kernel %.1f%%  (u=%d v=%d k=%d)" %
          (100 * idle_frac, 100 * kern_frac,
           by.get("u", 0), by.get("v", 0), by.get("k", 0)))
    print("  SYS_POLL: %d  (%.1f/s)   floor: idle >= %.0f%%  poll <= %.0f/s" %
          (poll, poll_rate, 100 * args.idle_floor, args.poll_max))
    if lat:
        print("  keystroke->echo (telnet, %d keys): p50 %.0f  p95 %.0f  p99 %.0f  max %.0f ms"
              "   limit: %.0f/%.0f/%.0f ms" %
              (lat["n"], lat["p50_ms"], lat["p95_ms"], lat["p99_ms"], lat["max_ms"],
               args.p50_max, args.p95_max, args.p99_max))
    print("check-a2-2215-idle: %s" % verdict)
    if not args.keep:
        for p in (args.prof, args.runlog, args.boot):  # user1.* stay: tiny
            try:
                os.unlink(p)
            except OSError:
                pass
    return 0 if verdict == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
