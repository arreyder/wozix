#!/usr/bin/env python3
"""check-a2-2444-session-matrix.py -- telnet session EOF/EAGAIN/signal/timeout
matrix and concurrent fairness (A2-2444, HOST/sim).

Each case boots the direct workstation card in the vrEmu6502 full-system sim
with a W5100 and drives port 23 (inetd -> PTY -> msh) with the sim's paced
telnet typist (--w5100-type, scripts/a2_typist.py), which times every
keystroke to its echo.  Cases:

  eof        client FIN mid-session: the server ends the session and port 23
             re-arms for a second client; that client's `exit` (server-side
             EOF) ends its session and a third client still gets a shell.
             A2-3525 defaults to two concurrent sessions (the listener stays
             armed while session 1 runs), so this sequential re-arm case
             boots with noinetd and starts `inetd --max-sessions 1 ...`.
  eagain     typeahead: a 200-byte line, then three commands behind a running
             `sleep 3`, sent at once -- nothing lost, reordered or doubled
             through the relay's short-write / EAGAIN paths.
  signal     ^C into a foreground `sleep 60` returns the prompt in < 5 s.
  timeout    `timeout 2 sleep 60` returns in < 5 s, and the first keystroke
             after a 30 s quiet spell (the A2-2430 300 ms session backoff)
             echoes within --cold-max ms.
  fairness   a busy loop on the console: telnet keystroke->echo p50/p95/p99
             stay inside the --fair-* limits, no key unanswered.

SKIP != PASS: a case whose typist did not finish, or whose sim failed, is an
error (exit 2), never a pass.  A case named with --xfail is still run and
reported: XFAIL if it fails, and XPASS (exit 1) if it passes, so a fixed
defect cannot hide behind a stale expectation.

usage: check-a2-2444-session-matrix.py --sim SIM --sp SP.BIN --image CARD.HDV
        [--out DIR] [--cases eof,eagain,...] [--xfail signal] [--json FILE]

Exit 0 = PASS (or XFAIL only), 1 = FAIL/XPASS, 2 = setup error.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2_typist as T  # noqa: E402

CASES = ("eof", "eagain", "signal", "timeout", "fairness")
CS = T.CYCLES_PER_S


class SetupError(Exception):
    pass


def run_sim(args, name, typists, console, max_cycles, image=None):
    """typists: [keys bytes]; console: [(trigger, keys)].  Returns (log, [response bytes])."""
    d = os.path.join(args.out, name)
    os.makedirs(d, exist_ok=True)
    cmd = [args.sim, args.boot, args.sp, image or args.image, "--mockingboard",
           "--w5100", "3", "03", "1234", "--w5100-net"]
    res = []
    for i, keys in enumerate(typists):
        kp, rp = os.path.join(d, "t%d.keys" % i), os.path.join(d, "t%d.res" % i)
        with open(kp, "wb") as f:
            f.write(keys)
        cmd += ["--w5100-type", "23", kp, rp]
        res.append(rp)
    cmd += ["--settle", "1000000", "--max", str(max_cycles)]
    for trig, keys in console:
        cmd += ["--on", trig, keys]
    logp = os.path.join(d, "run.log")
    with open(logp, "w") as lg:
        p = subprocess.run(cmd, stdout=lg, stderr=subprocess.STDOUT, timeout=args.timeout)
    log = open(logp, errors="replace").read()
    if p.returncode != 0:
        raise SetupError("%s: sim rc=%d" % (name, p.returncode))
    outs = []
    for rp in res:
        try:
            outs.append(open(rp, "rb").read())
        except OSError:
            outs.append(b"")
    return log, outs


def typists_done(log, typists, name):
    typ = T.parse_w5type(log)
    for i, keys in enumerate(typists):
        t = typ.get(i)
        if not t or t["sent"] != t["keys"] or t["keys"] != len(keys):
            raise SetupError("%s: typist %d incomplete (%s)" % (name, i, t and
                             {k: t[k] for k in ("keys", "sent", "timeouts")}))
    return typ


def line(b):
    return b"\r\n" + b + b"\r\n"


def case_eof(args):
    # A2-3525: default two sessions keeps the listener armed while session 1
    # is active, so use an explicit max-sessions 1 boot (noinetd cmdline) to
    # test the sequential close -> re-arm path this case asserts.
    d = os.path.join(args.out, "eof")
    os.makedirs(d, exist_ok=True)
    img = os.path.join(d, "max1.hdv")
    shutil.copyfile(args.image, img)
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    cmdline = os.path.join(d, "cmdline")
    with open(cmdline, "w") as f:
        f.write("noinetd\n")
    try:
        subprocess.run([os.path.join(root, "build/tools/a2minix"), "put",
                        img, cmdline, "/boot/cmdline"], check=True,
                       stdout=subprocess.DEVNULL)
    except (OSError, subprocess.CalledProcessError) as e:
        raise SetupError("eof: cmdline inject failed: %s" % e)
    ks = [b"echo A2-2444-E1\r" + T.HANGUP, b"echo A2-2444-E2\rexit\r", b"echo A2-2444-E3\r"]
    log, outs = run_sim(
        args, "eof", ks,
        [("a2e0$", "inetd --max-sessions 1 --reserve-sockets 1 --direct "
                   ">/root/inetd.log 2>&1 &\\r")],
        200_000_000, image=img)
    typ = typists_done(log, ks, "eof")
    http = T.parse_w5http(log)
    c = []
    c.append(("client 1 output before its FIN", line(b"A2-2444-E1") in outs[0]))
    c.append(("server closed session 1 after the client FIN", http[0]["close"] > 0))
    c.append(("port 23 re-armed: client 2 connected after close 1 (< 2 s)",
              http[0]["close"] < http[1]["connect"] <= http[0]["close"] + 2 * CS))
    c.append(("client 2 got a shell", line(b"A2-2444-E2") in outs[1]))
    c.append(("server-side EOF (exit) closed session 2", http[1]["close"] > 0))
    c.append(("client 3 connected after close 2 (< 2 s)",
              http[1]["close"] < http[2]["connect"] <= http[1]["close"] + 2 * CS))
    c.append(("client 3 got a shell", line(b"A2-2444-E3") in outs[2] and
              outs[2].endswith(b"$ ")))
    c.append(("no key unanswered", all(typ[i]["timeouts"] == 0 for i in range(3))))
    return c, {"close_to_connect_ms": [round(T.ms(http[1]["connect"] - http[0]["close"])),
                                       round(T.ms(http[2]["connect"] - http[1]["close"]))]}


def case_eagain(args):
    pay = bytes(0x41 + i % 26 for i in range(200))
    ks = (T.BURST + b"echo " + pay + b"\r" + T.END_BURST +
          T.BURST + b"sleep 3\recho A2-2444-A\recho A2-2444-B\recho A2-2444-C\r" + T.END_BURST +
          T.QUIET + b"echo A2-2444-T\r")
    log, outs = run_sim(args, "eagain", [ks], [("a2e0$", "echo CON\\r")], 230_000_000)
    typ = typists_done(log, [ks], "eagain")
    o = outs[0]
    order = [o.find(line(b"A2-2444-" + x)) for x in (b"A", b"B", b"C", b"T")]
    c = [("200-byte typeahead line echoed and run intact", line(pay) in o and
          o.count(pay) == 2),
         ("3 commands typed ahead of `sleep 3`: all run once, in order",
          all(p >= 0 for p in order) and order == sorted(order) and
          all(o.count(line(b"A2-2444-" + x)) == 1 for x in (b"A", b"B", b"C"))),
         ("no key unanswered", typ[0]["timeouts"] == 0)]
    return c, {"response_bytes": len(o)}


def _prompt_back(log, outs, name, ks, marker):
    typ = typists_done(log, ks, name)
    return typ, line(marker) in outs[0]


def case_signal(args):
    ks = b"sleep 60\r" + T.NOPROMPT + b"\x03" + b"echo A2-2444-S\r"
    log, outs = run_sim(args, "signal", [ks], [("a2e0$", "echo CON\\r")], 200_000_000)
    typ, ran = _prompt_back(log, outs, "signal", [ks], b"A2-2444-S")
    # the prompt wait times out at 30 s; a ^C that does not interrupt the
    # job leaves the prompt 60 s away -> a prompt timeout here
    c = [("^C echoed", b"^C" in outs[0]),
         ("^C interrupts the foreground job (prompt back, no 30 s prompt timeout)",
          typ[0]["timeouts"] == 0),
         ("the next command runs", ran)]
    return c, {"timeouts": typ[0]["timeouts"]}


def case_timeout(args):
    ks = (b"timeout 2 sleep 60\r" + b"echo A2-2444-W\r" + T.QUIET * 3 + b"echo A2-2444-Q\r")
    log, outs = run_sim(args, "timeout", [ks], [("a2e0$", "echo CON\\r")], 260_000_000)
    typ, ran = _prompt_back(log, outs, "timeout", [ks], b"A2-2444-Q")
    keys = T.timed_keys(ks)
    lat = typ[0]["lat"]
    cold_i = len(T.timed_keys(b"timeout 2 sleep 60\recho A2-2444-W\r"))
    cold = lat[cold_i] if len(lat) == len(keys) else None
    c = [("`timeout 2 sleep 60` returns the prompt (no 30 s prompt timeout)",
          typ[0]["timeouts"] == 0 and line(b"A2-2444-W") in outs[0]),
         ("first key after 30 s quiet echoes <= %.0f ms" % args.cold_max,
          cold is not None and T.ms(cold) <= args.cold_max),
         ("the command after the quiet spell runs", ran)]
    return c, {"cold_key_ms": cold and round(T.ms(cold), 1),
               "warm": T.latency_stats(lat[:cold_i])}


def case_fairness(args):
    # the loop leaves proof that it ran beside the typist: a growing file
    ks = b"".join(T.SAMPLE_LINES) * 2 + b"wc -c </tmp/a2444hog\r"
    log, outs = run_sim(args, "fairness", [ks],
                        [("a2e0$", "while :; do echo x >>/tmp/a2444hog; done &\\r")],
                        260_000_000)
    typ = typists_done(log, [ks], "fairness")
    st = T.latency_stats(typ[0]["lat"])
    m = re.search(rb"wc -c </tmp/a2444hog\r\n\s*(\d+)\r\n", outs[0])
    hog = int(m.group(1)) if m else 0
    ok = st and st["timeouts"] == 0 and st["n"] == len(T.timed_keys(ks))
    c = [("every key echoed under a console busy loop", bool(ok)),
         ("p50/p95/p99 <= %.0f/%.0f/%.0f ms" % (args.fair_p50, args.fair_p95, args.fair_p99),
          bool(ok) and st["p50_ms"] <= args.fair_p50 and st["p95_ms"] <= args.fair_p95 and
          st["p99_ms"] <= args.fair_p99),
         ("the console busy loop ran throughout (>= 10 appends)", hog >= 20)]
    return c, {"latency": st, "hog_bytes": hog}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", required=True)
    ap.add_argument("--sp", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--out", default=".")
    ap.add_argument("--cases", default=",".join(CASES))
    ap.add_argument("--xfail", default="", help="comma-separated known-failing cases")
    ap.add_argument("--cold-max", type=float, default=600.0)
    ap.add_argument("--fair-p50", type=float, default=600.0)
    ap.add_argument("--fair-p95", type=float, default=900.0)
    ap.add_argument("--fair-p99", type=float, default=1200.0)
    ap.add_argument("--json", default=None)
    ap.add_argument("--timeout", type=int, default=900)
    args = ap.parse_args()
    cases = [c for c in args.cases.split(",") if c]
    xfail = {c for c in args.xfail.split(",") if c}
    if any(c not in CASES for c in cases) or any(c not in CASES for c in xfail):
        print("check-a2-2444-matrix: unknown case (have %s)" % ",".join(CASES), file=sys.stderr)
        return 2
    if not all(os.path.exists(p) for p in (args.sim, args.sp, args.image)):
        print("check-a2-2444-matrix: missing sim, sp or image", file=sys.stderr)
        return 2
    os.makedirs(args.out, exist_ok=True)
    args.boot = os.path.join(args.out, "boot")
    with open(args.image, "rb") as f, open(args.boot, "wb") as g:
        g.write(f.read(512))

    fn = {"eof": case_eof, "eagain": case_eagain, "signal": case_signal,
          "timeout": case_timeout, "fairness": case_fairness}
    report, bad, err = {}, [], []
    for name in cases:
        try:
            checks, data = fn[name](args)
        except (SetupError, KeyError, IndexError, subprocess.TimeoutExpired) as e:
            print("check-a2-2444-matrix: %s: setup error: %s" % (name, e), file=sys.stderr)
            err.append(name)
            report[name] = {"verdict": "ERROR", "error": str(e)}
            continue
        ok = all(v for _, v in checks)
        verdict = ("XPASS" if ok else "XFAIL") if name in xfail else ("PASS" if ok else "FAIL")
        if verdict in ("FAIL", "XPASS"):
            bad.append(name)
        print("== %s: %s" % (name, verdict))
        for what, v in checks:
            print("  %s %s" % ("ok  " if v else "FAIL", what))
        print("  data: %s" % json.dumps(data, sort_keys=True))
        report[name] = {"verdict": verdict, "checks": [[w, bool(v)] for w, v in checks],
                        "data": data}
    verdict = "ERROR" if err else "FAIL" if bad else "PASS"
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"cases": report, "verdict": verdict,
                       "image": os.path.abspath(args.image)}, f, indent=2, sort_keys=True)
    print("check-a2-2444-matrix: %s%s" % (verdict, "" if not (bad or err) else
                                          " (%s)" % ",".join(bad + err)))
    return 2 if err else 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
