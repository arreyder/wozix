#!/usr/bin/env python3
"""measure-a2-3525-bar3.py -- A2-3525 bar 3: the old and new /bin/inetd cards
under one simulator (HOST/sim). Measures, does not gate.

For each card: the A2-2215 idle gate with 0 and 1 telnet session (occupancy,
SYS_POLL rate, keystroke->echo), the same gate with a second idle telnet
client, and the 2,000-line bulk relay of check-a2-3525-inetd-event-sim.py.

usage: measure-a2-3525-bar3.py --sim SIM --sp SP.BIN --out DIR
        --base CARD LISTING --head CARD LISTING
"""
import argparse
import concurrent.futures
import importlib.util
import json
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import a2_typist  # noqa: E402

GAPS = ("110", "130", "150", "170", "190", "210", "230")
IDLE = HERE / "check-a2-2215-idle-sim.py"


def variant(mode, argv):
    """Run the idle gate with a second telnet client that types one command
    and then stays at its prompt (inetd that relays one session leaves it
    queued), or, mode "gap=N", with the typist's key gap set to N ms."""
    spec = importlib.util.spec_from_file_location("idle_gate", IDLE)
    gate = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gate)
    one = gate.user_args

    def user_args(args):
        sim, keys = one(args)
        if mode.startswith("gap="):
            sim.insert(sim.index("--w5100-type") + 4, mode[4:])
            return sim, keys
        req = Path(args.out) / "user2.keys"
        req.write_bytes(b"echo A2-3623-U2\r")
        sim += ["--w5100-type", "23", str(req), str(Path(args.out) / "user2.res")]
        return sim, keys

    gate.user_args = user_args
    sys.argv = [str(IDLE)] + argv
    return gate.main()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", required=True)
    ap.add_argument("--sp", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--base", nargs=2, required=True, metavar=("CARD", "LISTING"))
    ap.add_argument("--head", nargs=2, required=True, metavar=("CARD", "LISTING"))
    args = ap.parse_args()
    out = Path(args.out).resolve()
    jobs = {}
    for side, (card, listing) in (("base", args.base), ("head", args.head)):
        for n in (0, 1, 2):
            d = out / ("%s-idle%d" % (side, n))
            d.mkdir(parents=True, exist_ok=True)
            argv = ["--sim", args.sim, "--sp", args.sp, "--image", card,
                    "--listing", listing, "--out", str(d), "--keep",
                    "--users", str(min(n, 1)), "--json", str(d / "idle.json")]
            jobs[(side, "idle%d" % n)] = (
                [sys.executable, str(__file__), "--variant", "two"] + argv
                if n == 2 else [sys.executable, str(IDLE)] + argv)
        for gap in GAPS:
            d = out / ("%s-gap%s" % (side, gap))
            d.mkdir(parents=True, exist_ok=True)
            jobs[(side, "gap%s" % gap)] = [
                sys.executable, str(__file__), "--variant", "gap=%s" % gap,
                "--sim", args.sim, "--sp", args.sp, "--image", card,
                "--listing", listing, "--out", str(d), "--keep",
                "--users", "1", "--json", str(d / "idle.json")]
        d = out / (side + "-bulk")
        jobs[(side, "bulk")] = [
            sys.executable, str(HERE / "check-a2-3525-inetd-event-sim.py"),
            "--sim", args.sim, "--sp", args.sp, "--image", card,
            "--root", str(HERE.parent), "--out", str(d), "--cases", "bulk",
            "--json", str(out / (side + "-bulk.json"))]

    def json_path(key):
        side, what = key
        if what == "bulk":
            return out / (side + "-bulk.json")
        return out / ("%s-%s" % (side, what)) / "idle.json"

    def run(item):
        key, cmd = item
        # A2-3749 EVID-01: never consume a stale measurement.  Remove the
        # job's JSON (and the idle gate's .run log pooled for latency)
        # before spawning, so any file present afterwards is this run's.
        json_path(key).unlink(missing_ok=True)
        if key[1] != "bulk":
            (out / ("%s-%s" % key) / "idle.run").unlink(missing_ok=True)
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=1800)
        (out / ("%s-%s.log" % key)).write_text(p.stdout + p.stderr)
        return key, p.returncode

    failures = []
    with concurrent.futures.ThreadPoolExecutor(4) as ex:
        for (side, what), rc in ex.map(run, jobs.items()):
            print("== %s %s rc=%d" % (side, what, rc))
            if rc != 0:
                failures.append("%s %s: child rc=%d" % (side, what, rc))
            if what.startswith(("idle", "gap")):
                d = out / ("%s-%s" % (side, what))
                if not (d / "idle.json").exists():
                    print((out / ("%s-%s.log" % (side, what))).read_text()[-600:])
                    continue
                try:
                    r = json.loads((d / "idle.json").read_text())
                except (OSError, ValueError) as e:
                    failures.append("%s %s: idle.json missing/unreadable: %s"
                                    % (side, what, e))
                    continue
                need = ("idle_fraction", "kernel_fraction", "sys_poll_per_s",
                        "window_guest_s", "keystroke_latency")
                if any(k not in r for k in need):
                    failures.append("%s %s: idle.json missing metrics %s"
                                    % (side, what,
                                       [k for k in need if k not in r]))
                    continue
                served = None
                if what == "idle2":
                    res = d / "user2.res"
                    served = res.exists() and b"\r\nA2-3623-U2\r\n" in res.read_bytes()
                print(json.dumps({"idle_fraction": r["idle_fraction"],
                                  "kernel_fraction": r["kernel_fraction"],
                                  "polls_per_s": r["sys_poll_per_s"],
                                  "window_s": r["window_guest_s"],
                                  "second_served": served,
                                  "latency": r["keystroke_latency"]}))
            else:
                try:
                    r = json.loads((out / (side + "-bulk.json")).read_text())
                    c = r["cases"]["bulk"]
                    if r.get("verdict") != "PASS" or c.get("verdict") != "PASS":
                        failures.append("%s bulk: verdict %r/%r (want PASS)"
                                        % (side, r.get("verdict"),
                                           c.get("verdict")))
                    if any(k not in c.get("data", {}) for k in
                           ("span_cycles", "sends", "match")):
                        failures.append("%s bulk: missing data metrics" % side)
                except (OSError, ValueError, KeyError) as e:
                    failures.append("%s bulk: bulk.json missing/unreadable: %s"
                                    % (side, e))
                    continue
                print(json.dumps({"verdict": c["verdict"], "checks": c.get("checks"),
                                  "span_cycles": c.get("data", {}).get("span_cycles"),
                                  "sends": c.get("data", {}).get("sends"),
                                  "match": c.get("data", {}).get("match")}))
    for side in ("base", "head"):
        lat = []
        try:
            for gap in GAPS:
                run_log = (out / ("%s-gap%s" % (side, gap)) / "idle.run").read_text(
                    errors="replace")
                lat += a2_typist.parse_w5type(run_log)[0]["lat"]
            if not lat:
                raise ValueError("no latency samples parsed")
        except (OSError, ValueError, IndexError, KeyError) as e:
            failures.append("%s latency pooling: %s" % (side, e))
            continue
        print("== %s latency pooled over gaps %s: %s" % (
            side, ",".join(GAPS), json.dumps(a2_typist.latency_stats(lat))))
    if failures:
        print("measure-a2-3525-bar3: FAIL (%d failures)" % len(failures))
        for f in failures:
            print("  FAIL " + f)
        return 1
    print("measure-a2-3525-bar3: PASS (all sub-runs present, rc=0)")
    return 0


if __name__ == "__main__":
    if sys.argv[1:2] == ["--variant"]:
        sys.exit(variant(sys.argv[2], sys.argv[3:]))
    sys.exit(main())
