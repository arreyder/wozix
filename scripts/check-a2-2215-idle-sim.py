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
        [--out DIR] [--window CYCLES] [--idle-floor F] [--poll-max R]
        [--json FILE] [--keep]

Exit 0 = PASS, 1 = FAIL, 2 = usage/setup error.
"""
import argparse
import collections
import json
import os
import re
import subprocess
import sys

IDLE_LO, IDLE_HI = 0xA2AE, 0xA2CE      # playtestb.s IDLE_PROC..PARENT_PROC
POLL_ADDR = "407E"                      # procpoll.s POLL_SYSCALL
MB_ADDR = "2C06"                        # timer.s TIMER_ISR_MB (60 Hz path)
BOOT_TICKS = 60                         # guest timer ticks per second


def run_sim(args):
    cmd = [args.sim, args.boot, args.sp, args.image,
           "--mockingboard", "--w5100", "3", "03", "1234",
           "--settle", "1000000", "--max", str(args.window),
           "--count", "poll=k:" + POLL_ADDR,
           "--count", "mb=k:" + MB_ADDR,
           "--profile", args.prof,
           "--on", "a2e0$", "echo A2-2215-IDLE\\r"]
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


def occupancy(prof_path):
    tot = collections.Counter()
    idle = 0
    if not os.path.exists(prof_path):
        return None
    for line in open(prof_path, errors="replace"):
        f = line.split()
        if len(f) != 3:
            continue
        ctx, pc, cyc = f[0], int(f[1], 16), int(f[2])
        tot[ctx] += cyc
        if ctx == "u" and IDLE_LO <= pc < IDLE_HI:
            idle += cyc
    total = sum(tot.values())
    return {"total": total, "idle": idle, "by_context": dict(tot)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", required=True)
    ap.add_argument("--sp", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--out", default=".")
    ap.add_argument("--window", type=int, default=190_000_000,
                    help="sim cycles (boot ~55M + ~120 s idle)")
    ap.add_argument("--idle-floor", type=float, default=0.85)
    ap.add_argument("--poll-max", type=float, default=20.0,
                    help="max SYS_POLL per guest second")
    ap.add_argument("--json", default=None)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--timeout", type=int, default=900)
    args = ap.parse_args()

    if not os.path.exists(args.sim) or not os.path.exists(args.image):
        print("check-a2-2215-idle: missing sim or image", file=sys.stderr)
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
    occ = occupancy(args.prof)

    if rc != 0 or not occ or not counts.get("mb"):
        print("check-a2-2215-idle: sim failed (rc=%d counts=%s)" % (rc, counts),
              file=sys.stderr)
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
    verdict = "PASS" if (ok_idle and ok_poll) else "FAIL"

    res = {
        "image": os.path.abspath(args.image),
        "window_guest_s": round(window_s, 1),
        "cycles": occ["total"],
        "idle_cycles": occ["idle"],
        "idle_fraction": round(idle_frac, 4),
        "kernel_fraction": round(kern_frac, 4),
        "by_context": by,
        "sys_poll": poll,
        "sys_poll_per_s": round(poll_rate, 1),
        "idle_floor": args.idle_floor,
        "poll_max": args.poll_max,
        "verdict": verdict,
    }
    if args.json:
        with open(args.json, "w") as f:
            json.dump(res, f, indent=2, sort_keys=True)
    print("check-a2-2215-idle: window %.0f s  cycles %d" %
          (window_s, occ["total"]))
    print("  occupancy: idle %.1f%%  kernel %.1f%%  (u=%d v=%d k=%d)" %
          (100 * idle_frac, 100 * kern_frac,
           by.get("u", 0), by.get("v", 0), by.get("k", 0)))
    print("  SYS_POLL: %d  (%.1f/s)   floor: idle >= %.0f%%  poll <= %.0f/s" %
          (poll, poll_rate, 100 * args.idle_floor, args.poll_max))
    print("check-a2-2215-idle: %s" % verdict)
    if not args.keep:
        for p in (args.prof, args.runlog, args.boot):
            try:
                os.unlink(p)
            except OSError:
                pass
    return 0 if verdict == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
