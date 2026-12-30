#!/usr/bin/env python3
"""measure-a2-2217-idle.py -- A2-2217 multi-session idle + 95% stretch audit.

HOST/sim measurement (vrEmu6502 cycle-exact, stock 1.023 MHz //e timing):

  * occupancy at 0 clients (W5100 listener active), 0 clients with inetd
    stopped / no chip, 1 idle telnet session (the product's concurrent
    maximum), and synthetic 2/3-session (2/3 extra PTY relay pollers)
    configurations up to the kernel's four-PTY-pair ceiling;
  * SYS_POLL/kernel-entry rates and argument-mask split (mask=0 listener
    sleeps vs console+PTY poll() vs session PTY poll), so the 60 Hz wake
    coupling is visible rather than hidden in one counter;
  * responsiveness: guest-side wake samples in 60 Hz ticks (p50/p95/p99)
    for pipe input, W5100 TCP echo (peer 203.0.113.1:7), with/without one
    foreground CPU hog; cycle-exact console key->GOT trials; foreground
    burn loop rate (fairness).

The injected /bin/idleload is measurement-only: it is put into a COPY of
the workstation card under --out, never into the card under test.  Every
sim run is bounded by --max and ends with the host process; no MAME/bench
leases are touched and no files are left running.

usage: measure-a2-2217-idle.py --sim SIM --sp SP.BIN --image CARD.HDV
        [--listing LISTING] [--out DIR] [--jobs 4]
        [--max-cycles 300000000] [--json FILE]
"""
import argparse
import collections
import concurrent.futures
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_LISTING = os.path.join(ROOT, "build", "direct", "maux", "build",
                               "MAUXPLAY.SYSTEM_Output.txt")
IDLE_LO = IDLE_HI = 0
POLL_ADDR = ""
POLL_MASK_PC = ""
MB_ADDR = ""
TICKS_PER_S = 60.0
MHZ = 1.0218                  # stock Apple //e guest clock, sim cycles/us


def parse_idle_symbols(path):
    """Resolve shifted kernel addresses from the direct-kernel listing."""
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
    for name in ("IDLE_PROC", "POLL_SYSCALL", "TIMER_ISR_MB", "PRC_PARM"):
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
        "IDLE_LO": lo,
        "IDLE_HI": hi,
        "POLL_ADDR": "%04X" % sym["POLL_SYSCALL"],
        # The counted post-copyout PC is POLL_SYSCALL+8; the mask operand
        # lives at PRC_PARM (old literals 4086@30A3 for 407E/30A3).
        "POLL_MASK_PC": "%04X@%04X" % (sym["POLL_SYSCALL"] + 8,
                                         sym["PRC_PARM"]),
        "MB_ADDR": "%04X" % (sym["TIMER_ISR_MB"] + 3),
    }


def parse_screen(log):
    return [m.group(1) for m in re.finditer(r"(?m)^SCREEN\s+\d+\|(.*)$", log)]


def parse_counts(log):
    c = {}
    for m in re.finditer(r"(?m)^COUNT (\S+) (\d+)$", log):
        c[m.group(1)] = int(m.group(2))
    return c


def parse_counta(log):
    h = collections.Counter()
    for m in re.finditer(r"(?m)^COUNTA (\S+) (\S+) (\d+)$", log):
        h[m.group(2)] += int(m.group(3))
    return dict(h)


def occupancy(prof):
    tot = collections.Counter()
    idle = 0
    for line in open(prof, errors="replace"):
        f = line.split()
        if len(f) != 3:
            continue
        ctx, pc, cyc = f[0], int(f[1], 16), int(f[2])
        tot[ctx] += cyc
        if ctx == "u" and IDLE_LO <= pc < IDLE_HI:
            idle += cyc
    total = sum(tot.values())
    if not total:
        return None
    return {
        "total_cycles": total,
        "idle_cycles": idle,
        "idle_fraction": round(idle / total, 5),
        "kernel_fraction": round(tot["k"] / total, 5),
        "user_active_fraction": round((tot["u"] - idle) / total, 5),
        "vfs_fraction": round(tot["v"] / total, 5),
        "by_context": dict(tot),
    }


def sim_common(sim, boot, sp, card):
    return [sim, boot, sp, card]


def run_logged(cmd, logpath, timeout=900):
    with open(logpath, "w") as lg:
        p = subprocess.run(cmd, stdout=lg, stderr=subprocess.STDOUT,
                           timeout=timeout)
    return p.returncode


def parse_marker_summary(screen, tag):
    pat = re.compile(rf"^{tag} n=(\d+) p50=(\d+) p95=(\d+) p99=(\d+) max=(\d+) ticks$")
    for line in screen:
        m = pat.match(line.strip())
        if m:
            return {
                "n": int(m.group(1)),
                "p50_ticks": int(m.group(2)),
                "p95_ticks": int(m.group(3)),
                "p99_ticks": int(m.group(4)),
                "max_ticks": int(m.group(5)),
                "p50_ms": round(int(m.group(2)) * 1000.0 / TICKS_PER_S, 1),
                "p95_ms": round(int(m.group(3)) * 1000.0 / TICKS_PER_S, 1),
                "p99_ms": round(int(m.group(4)) * 1000.0 / TICKS_PER_S, 1),
                "max_ms": round(int(m.group(5)) * 1000.0 / TICKS_PER_S, 1),
            }
    return None


def parse_state(log):
    m = re.search(r"(?m)^STATE .*cycles=(\d+) .*consumed=(\d+)", log)
    if not m:
        return None
    return {"cycles": int(m.group(1)), "consumed": int(m.group(2))}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", required=True)
    ap.add_argument("--sp", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--listing", default=DEFAULT_LISTING,
                    help="direct-kernel Merlin listing with kernel symbols")
    ap.add_argument("--out", default="build/workstation-test/a2-2217-idle-matrix")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--max-cycles", type=int, default=300000000)
    ap.add_argument("--json", default=None)
    ap.add_argument("--timeout", type=int, default=900)
    args = ap.parse_args()

    for p in (args.sim, args.sp, args.image):
        if not os.path.exists(p):
            print(f"measure-a2-2217-idle: missing {p}", file=sys.stderr)
            return 2
    if not os.path.exists(args.listing):
        print(f"measure-a2-2217-idle: missing {args.listing}", file=sys.stderr)
        return 2
    try:
        syms = parse_idle_symbols(args.listing)
    except ValueError as e:
        print(f"measure-a2-2217-idle: {e}", file=sys.stderr)
        return 2
    global IDLE_LO, IDLE_HI, POLL_ADDR, POLL_MASK_PC, MB_ADDR
    IDLE_LO, IDLE_HI = syms["IDLE_LO"], syms["IDLE_HI"]
    POLL_ADDR = syms["POLL_ADDR"]
    POLL_MASK_PC = syms["POLL_MASK_PC"]
    MB_ADDR = syms["MB_ADDR"]
    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)

    binpath = os.path.join(ROOT, "build/bin/maux-llvm/idleload.bin")
    try:
        subprocess.run(["make", "-s", "-C", ROOT, binpath], check=True)
    except Exception as e:
        print(f"measure-a2-2217-idle: build idleload failed: {e}", file=sys.stderr)
        return 2
    card = os.path.join(out, "card-idleload.hdv")
    shutil.copyfile(args.image, card)
    a2minix = os.path.join(ROOT, "build/tools/a2minix")
    subprocess.run([a2minix, "put", card, binpath, "/bin/idleload",
                    "--mode", "755", "--gid", "2048"], check=True)
    boot = os.path.join(out, "boot")
    with open(card, "rb") as f:
        first = f.read(512)
    with open(boot, "wb") as f:
        f.write(first)
    empty_req = os.path.join(out, "empty.req")
    open(empty_req, "wb").write(b"")

    def base_args(name, chip=True, net=False, extra=None):
        d = os.path.join(out, name)
        os.makedirs(d, exist_ok=True)
        cmd = sim_common(args.sim, boot, args.sp, card) + ["--mockingboard"]
        if chip:
            cmd += ["--w5100", "3", "03", "1234"]
            if net:
                cmd += ["--w5100-net"]
        if extra:
            cmd += extra
        return d, cmd

    # ---- occupancy runs: ~210 s guest window after the trigger keys ----
    def occ_run(name, kind, n):
        d, cmd = base_args(name, chip=(kind != "nochip"))
        prof = os.path.join(d, "idle.prof")
        cmd += ["--max", str(args.max_cycles),
                "--count", "poll=k:" + POLL_ADDR,
                "--count-a", "pmask=k:" + POLL_MASK_PC,
                "--count", "mb=k:" + MB_ADDR,
                "--profile", prof]
        resp = None
        if kind == "telnet1":
            resp = os.path.join(d, "session.res")
            cmd += ["--w5100-net", "--w5100-http", "23", empty_req, resp]
            cmd += ["--on", "a2e0$", "\\r", "--on", "+5000000", "\\r"]
        elif kind == "stopped":
            cmd += ["--on", "a2e0$", "service inetd stop\\r",
                    "--on", "+5000000", "\\r"]
        elif kind == "pty":
            cmd += ["--on", "a2e0$", f"service inetd stop; idleload sessions {n}\\r",
                    "--on", "+5000000", "\\r"]
        else:
            cmd += ["--on", "a2e0$", "\\r", "--on", "+5000000", "\\r"]
        log = os.path.join(d, "run.log")
        rc = run_logged(cmd, log, args.timeout)
        text = open(log, errors="replace").read()
        screen = parse_screen(text)
        oc = occupancy(prof)
        counts = parse_counts(text)
        st = parse_state(text)
        guest_s = counts.get("mb", 0) / TICKS_PER_S
        res = {
            "kind": kind,
            "sessions": None,
            "rc": rc,
            "window_guest_s": round(guest_s, 2),
            "counts": counts,
            "poll_masks": parse_counta(text),
            "state": st,
            "occupancy": oc,
            "poll_per_s": round(counts.get("poll", 0) / guest_s, 2) if guest_s else None,
            "session_bytes": os.path.getsize(resp) if resp and os.path.exists(resp) else None,
            "screen_tail": screen[-8:],
        }
        return name, res

    occ_jobs = [
        ("zero", "zero", 0),
        ("zero_nochip", "nochip", 0),
        ("zero_stopped", "stopped", 0),
        ("telnet1", "telnet1", 1),
        ("pty1", "pty", 1),
        ("pty2", "pty", 2),
        ("pty3", "pty", 3),
    ]

    # ---- probe / console / net / burn runs ----
    def simple_run(name, kind, extra_args, marker, chip=True, net=False,
                   http=None, max_cycles=260000000):
        d, cmd = base_args(name, chip=chip, net=net)
        if http:
            resp = os.path.join(d, "session.res")
            cmd += ["--w5100-http", "23", empty_req, resp]
        cmd += ["--max", str(max_cycles)] + extra_args
        log = os.path.join(d, "run.log")
        rc = run_logged(cmd, log, args.timeout)
        text = open(log, errors="replace").read()
        screen = parse_screen(text)
        return name, {
            "kind": kind,
            "rc": rc,
            "screen": screen,
            "marker_found": marker in "\n".join(screen) if marker else True,
            "state": parse_state(text),
            "wake": parse_marker_summary(screen, "WAKE"),
            "netwake": parse_marker_summary(screen, "NETWAKE"),
            "burn": next((l for l in screen if l.startswith("BURN ")), None),
        }

    probe_jobs = []
    # guest-side input wake (pipe) samples, chip present / 0 clients baseline
    probe_jobs.append(("wake_baseline", "wake_baseline", dict(
        extra_args=["--until", "IDLELOAD probe n=100 seed=7 hogs=0 ready",
                    "--on", "a2e0$", "idleload probe 100 7 0\\r"],
        marker="IDLELOAD probe n=100 seed=7 hogs=0 ready")))
    probe_jobs.append(("wake_telnet1", "wake_telnet1", dict(
        extra_args=["--until", "IDLELOAD probe n=100 seed=7 hogs=0 ready",
                    "--on", "a2e0$", "idleload probe 100 7 0\\r"],
        marker="IDLELOAD probe n=100 seed=7 hogs=0 ready",
        net=True, http=True)))
    probe_jobs.append(("wake_pty2", "wake_pty2", dict(
        extra_args=["--until", "IDLELOAD probe n=100 seed=7 hogs=0 ready",
                    "--on", "a2e0$",
                    "service inetd stop; idleload sessions 2; sleep 1; idleload probe 100 7 0\\r"],
        marker="IDLELOAD probe n=100 seed=7 hogs=0 ready")))
    probe_jobs.append(("wake_pty2_hog1", "wake_pty2_hog1", dict(
        extra_args=["--until", "IDLELOAD probe n=100 seed=7 hogs=1 ready",
                    "--on", "a2e0$",
                    "service inetd stop; idleload sessions 2; sleep 1; idleload probe 100 7 1\\r"],
        marker="IDLELOAD probe n=100 seed=7 hogs=1 ready")))
    probe_jobs.append(("net_baseline", "net_baseline", dict(
        extra_args=["--until", "IDLELOAD net n=64 done=64 ready",
                    "--on", "a2e0$", "idleload net 64\\r"],
        marker="IDLELOAD net n=64 done=64 ready", net=True)))
    probe_jobs.append(("net_pty2", "net_pty2", dict(
        extra_args=["--until", "IDLELOAD net n=64 done=64 ready",
                    "--on", "a2e0$",
                    "service inetd stop; idleload sessions 2; sleep 1; idleload net 64\\r"],
        marker="IDLELOAD net n=64 done=64 ready", net=True)))
    probe_jobs.append(("burn_baseline", "burn_baseline", dict(
        extra_args=["--until", "BURN ticks=",
                    "--on", "a2e0$", "idleload burn 180\\r"],
        marker="BURN ticks=")))
    probe_jobs.append(("burn_pty2", "burn_pty2", dict(
        extra_args=["--until", "BURN ticks=",
                    "--on", "a2e0$",
                    "service inetd stop; idleload sessions 2; sleep 1; idleload burn 180\\r"],
        marker="BURN ticks=")))
    # console key->GOT cycle-exact trials
    probe_jobs.append(("console_baseline", "console_baseline", dict(
        extra_args=["--until", "GOT",
                    "--on", "a2e0$", "lattest 0\\r", "--on", "READY", "x\\r"],
        marker="GOT")))
    probe_jobs.append(("console_telnet1", "console_telnet1", dict(
        extra_args=["--until", "GOT",
                    "--on", "a2e0$", "lattest 0\\r", "--on", "READY", "x\\r"],
        marker="GOT", net=True, http=True)))
    probe_jobs.append(("console_pty2", "console_pty2", dict(
        extra_args=["--until", "GOT",
                    "--on", "a2e0$",
                    "service inetd stop; idleload sessions 2; sleep 1; lattest 0\\r",
                    "--on", "READY", "x\\r"],
        marker="GOT")))
    probe_jobs.append(("console_pty2_hog1", "console_pty2_hog1", dict(
        extra_args=["--until", "GOT",
                    "--on", "a2e0$",
                    "service inetd stop; idleload sessions 2; sleep 1; lattest 1\\r",
                    "--on", "READY", "x\\r"],
        marker="GOT")))

    occ = {}
    probes = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as ex:
        futs = {}
        for name, kind, n in occ_jobs:
            futs[ex.submit(occ_run, name, kind, n)] = ("occ", name)
        for name, kind, kw in probe_jobs:
            futs[ex.submit(simple_run, name, kind, **kw)] = ("probe", name)
        for f in concurrent.futures.as_completed(futs):
            typ, name = futs[f]
            try:
                n2, res = f.result()
            except Exception as e:
                print(f"measure-a2-2217-idle: {name} failed: {e}", file=sys.stderr)
                raise
            (occ if typ == "occ" else probes)[n2] = res

    # synthesize console latencies
    console = {}
    for name in ("console_baseline", "console_telnet1", "console_pty2",
                 "console_pty2_hog1"):
        st = probes[name].get("state")
        lat = st["cycles"] - st["consumed"] if st else None
        console[name] = {
            "latency_cycles": lat,
            "latency_ms": round(lat * 1000.0 / (MHZ * 1e6), 1) if lat else None,
            "marker_found": probes[name]["marker_found"],
            "state": st,
        }

    burn = {}
    for name in ("burn_baseline", "burn_pty2"):
        line = probes[name].get("burn")
        m = re.match(r"BURN ticks=(\d+) loops=(\d+)", line or "")
        burn[name] = {
            "ticks": int(m.group(1)) if m else None,
            "loops": int(m.group(2)) if m else None,
            "marker_found": probes[name]["marker_found"],
        }
    if burn["burn_baseline"]["loops"] and burn["burn_pty2"]["loops"]:
        burn["pty2_to_baseline_ratio"] = round(
            burn["burn_pty2"]["loops"] / burn["burn_baseline"]["loops"], 4)

    # ---- verdict checks ----
    checks = {}
    def ck(name, ok, detail):
        checks[name] = {"ok": bool(ok), "detail": detail}

    for name in occ:
        o = occ[name]["occupancy"]
        ck(f"occupancy_{name}_parsed", bool(o), occ[name]["window_guest_s"])
    if occ["zero"]["occupancy"]:
        ck("zero_idle_ge_0.85", occ["zero"]["occupancy"]["idle_fraction"] >= 0.85,
           occ["zero"]["occupancy"]["idle_fraction"])
        ck("zero_poll_per_s_le_20", occ["zero"]["poll_per_s"] <= 20.0,
           occ["zero"]["poll_per_s"])
    if occ["zero_nochip"]["occupancy"]:
        ck("zero_nochip_idle_ge_0.90",
           occ["zero_nochip"]["occupancy"]["idle_fraction"] >= 0.90,
           occ["zero_nochip"]["occupancy"]["idle_fraction"])
    if occ["zero_stopped"]["occupancy"]:
        ck("zero_stopped_idle_ge_0.90",
           occ["zero_stopped"]["occupancy"]["idle_fraction"] >= 0.90,
           occ["zero_stopped"]["occupancy"]["idle_fraction"])
    if occ["telnet1"]["occupancy"]:
        ck("telnet1_idle_ge_0.78",
           occ["telnet1"]["occupancy"]["idle_fraction"] >= 0.78,
           occ["telnet1"]["occupancy"]["idle_fraction"])
        ck("telnet1_session_alive",
           occ["telnet1"]["session_bytes"] and occ["telnet1"]["session_bytes"] >= 8,
           occ["telnet1"]["session_bytes"])
        ck("telnet1_poll_per_s_le_40", occ["telnet1"]["poll_per_s"] <= 40.0,
           occ["telnet1"]["poll_per_s"])
    pty_floors = {1: 0.75, 2: 0.55, 3: 0.45}
    for n in (1, 2, 3):
        k = f"pty{n}"
        if occ[k]["occupancy"]:
            ck(f"{k}_idle_ge_{pty_floors[n]:.2f}",
               occ[k]["occupancy"]["idle_fraction"] >= pty_floors[n],
               occ[k]["occupancy"]["idle_fraction"])
            ck(f"{k}_poll_per_s_le_{20 + 35 * n}",
               occ[k]["poll_per_s"] <= 20 + 35 * n, occ[k]["poll_per_s"])
    for name in ("wake_baseline", "wake_telnet1", "wake_pty2", "wake_pty2_hog1"):
        w = probes[name].get("wake")
        ck(f"{name}_parsed", bool(w) and w["n"] == 100, w)
        if w:
            ck(f"{name}_p99_le_30", w["p99_ticks"] <= 30, w["p99_ticks"])
    for name in ("net_baseline", "net_pty2"):
        w = probes[name].get("netwake")
        ck(f"{name}_parsed", bool(w) and w["n"] == 64, w)
        if w:
            ck(f"{name}_p99_le_30", w["p99_ticks"] <= 30, w["p99_ticks"])
    for name in ("console_baseline", "console_telnet1", "console_pty2",
                 "console_pty2_hog1"):
        c = console[name]
        ck(f"{name}_found", c["marker_found"], c["marker_found"])
        ck(f"{name}_latency_lt_400k",
           c["latency_cycles"] is not None and 0 < c["latency_cycles"] < 400000,
           c["latency_cycles"])
    ck("burn_parsed", all(burn[k]["loops"] for k in ("burn_baseline", "burn_pty2")),
       burn)
    if "pty2_to_baseline_ratio" in burn:
        ck("burn_pty2_fair_ge_0.70", burn["pty2_to_baseline_ratio"] >= 0.70,
           burn["pty2_to_baseline_ratio"])

    failed = [k for k, v in checks.items() if not v["ok"]]
    summary = {
        "task": "A2-2217",
        "evidence_label": "HOST/sim (vrEmu6502 cycle-exact)",
        "max_cycles": args.max_cycles,
        "occupancy": occ,
        "probes": probes,
        "console": console,
        "burn": burn,
        "checks": checks,
        "failed_checks": failed,
        "verdict": "PASS" if not failed else "FAIL",
    }
    jpath = args.json or os.path.join(out, "idle-matrix.json")
    with open(jpath, "w") as f:
        json.dump(summary, f, indent=2, sort_keys=True)
        f.write("\n")

    print("measure-a2-2217-idle: occupancy (guest window, %idle / %kernel / %user-active / SYS_POLL/s)")
    for name in ("zero", "zero_nochip", "zero_stopped", "telnet1",
                 "pty1", "pty2", "pty3"):
        o = occ[name].get("occupancy")
        if o:
            print(f"  {name:12s} {occ[name]['window_guest_s']:6.1f}s  "
                  f"idle {100*o['idle_fraction']:5.1f}%  "
                  f"kernel {100*o['kernel_fraction']:5.1f}%  "
                  f"user-act {100*o['user_active_fraction']:4.1f}%  "
                  f"poll/s {occ[name]['poll_per_s']:5.1f}  "
                  f"masks {occ[name]['poll_masks']}")
    print("  responsiveness (ticks, 60 Hz; ms = ticks*16.7):")
    for name in ("wake_baseline", "wake_telnet1", "wake_pty2", "wake_pty2_hog1"):
        w = probes[name].get("wake")
        if w:
            print(f"  {name:18s} p50 {w['p50_ticks']:2d} ({w['p50_ms']:5.1f} ms)  "
                  f"p95 {w['p95_ticks']:2d}  p99 {w['p99_ticks']:2d}  max {w['max_ticks']:2d}")
    for name in ("net_baseline", "net_pty2"):
        w = probes[name].get("netwake")
        if w:
            print(f"  {name:18s} p50 {w['p50_ticks']:2d} ({w['p50_ms']:5.1f} ms)  "
                  f"p95 {w['p95_ticks']:2d}  p99 {w['p99_ticks']:2d}  max {w['max_ticks']:2d}")
    for name in ("console_baseline", "console_telnet1", "console_pty2",
                 "console_pty2_hog1"):
        c = console[name]
        print(f"  {name:18s} key->GOT {c['latency_cycles']} cyc ({c['latency_ms']} ms)")
    print(f"  burn baseline {burn.get('burn_baseline')} vs pty2 {burn.get('burn_pty2')} "
          f"ratio {burn.get('pty2_to_baseline_ratio')}")
    print(f"measure-a2-2217-idle: {summary['verdict']} "
          f"({len(checks) - len(failed)}/{len(checks)} checks), json {jpath}")
    if failed:
        for k in failed:
            print(f"  FAIL {k}: {checks[k]['detail']}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
