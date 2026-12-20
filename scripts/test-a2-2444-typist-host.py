#!/usr/bin/env python3
"""A2-2444: pure-HOST regression for the telnet typist latency helpers, the
idle gate's latency limits and the session matrix's fail-closed paths.

No sim boot, 0 guest bytes: a fake "sim" (this interpreter running a stub)
prints W5TYPE/W5HTTP lines.  SKIP != PASS: an incomplete typist, a missing
W5TYPE line or a failed sim must exit 2, never PASS; an --xfail case that
passes must exit 1 (XPASS).
"""
import importlib.util
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import a2_typist as T  # noqa: E402

MATRIX = os.path.join(ROOT, "scripts", "check-a2-2444-session-matrix.py")
spec = importlib.util.spec_from_file_location("a2_2444_matrix", MATRIX)
M = importlib.util.module_from_spec(spec)
spec.loader.exec_module(M)

checks, failed = 0, []


def ck(ok, what, detail=""):
    global checks
    checks += 1
    print("  %s %s%s" % ("ok  " if ok else "FAIL", what, "" if not detail else ": " + str(detail)))
    if not ok:
        failed.append(what)


# percentiles are nearest-rank: a reported p99 is a real sample
v = list(range(1, 101))
ck((T.percentile(v, 50), T.percentile(v, 95), T.percentile(v, 99), T.percentile(v, 100)) ==
   (50, 95, 99, 100), "nearest-rank p50/p95/p99/p100 of 1..100")
ck(T.percentile([7], 99) == 7, "single sample")
try:
    T.percentile([], 50)
    ck(False, "empty percentile raises")
except ValueError:
    ck(True, "empty percentile raises")

ks = b"ab\r" + T.QUIET + T.BURST + b"xyz\r" + T.END_BURST + T.NOPROMPT + b"\x03" + T.HANGUP
ck(T.timed_keys(ks) == [ord("a"), ord("b"), 13, 3], "control bytes and bursts are not timed",
   T.timed_keys(ks))

log = ("W5HTTP 0 port=23 connect=10 first=20 close=0 bytes=9\n"
       "W5TYPE 0 port=23 keys=5 sent=5 timeouts=1 bursts=0 hung=1 lat=1020484,T,2040968\n")
typ = T.parse_w5type(log)[0]
ck(typ["lat"] == [1020484, None, 2040968] and typ["hung"] and typ["timeouts"] == 1,
   "W5TYPE parse (T = timeout)", typ)
st = T.latency_stats(typ["lat"])
ck(st["n"] == 2 and st["timeouts"] == 1 and st["p50_ms"] == 1000.0 and st["max_ms"] == 2000.0,
   "latency_stats in ms, timeouts counted apart", st)
ck(T.parse_w5http(log)[0]["connect"] == 10, "W5HTTP parse")
ck(T.latency_stats([None]) is None, "no echoed key -> no stats")

with tempfile.TemporaryDirectory(prefix="a2-2444-typist-") as td:
    img = os.path.join(td, "img")
    with open(img, "wb") as f:
        f.write(b"\0" * 1024)

    def fake(lines, rc=0):
        p = os.path.join(td, "fake%d.py" % checks)
        with open(p, "w") as f:
            f.write("import sys\nsys.stdout.write(%r)\nsys.exit(%d)\n" % (lines, rc))
        w = os.path.join(td, "fake%d.sh" % checks)
        with open(w, "w") as f:
            f.write("#!/bin/sh\nexec %s -I %s \"$@\"\n" % (sys.executable, p))
        os.chmod(w, 0o755)
        return w

    def matrix(sim, *extra):
        j = os.path.join(td, "m%d.json" % checks)
        cp = subprocess.run([sys.executable, "-I", "-B", MATRIX, "--sim", sim, "--sp", img,
                             "--image", img, "--out", os.path.join(td, "o%d" % checks),
                             "--json", j] + list(extra), capture_output=True, timeout=60)
        return cp.returncode, (json.load(open(j)) if os.path.exists(j) else None)

    rc, js = matrix(fake(""), "--cases", "signal")
    ck(rc == 2 and js["verdict"] == "ERROR", "no W5TYPE line -> exit 2, not PASS", rc)
    rc, _ = matrix(fake("W5TYPE 0 port=23 keys=26 sent=20 timeouts=0 bursts=0 hung=0 lat=1\n"),
                   "--cases", "signal")
    ck(rc == 2, "typist that did not finish -> exit 2", rc)
    rc, _ = matrix(fake("", rc=3), "--cases", "eof")
    ck(rc == 2, "sim failure -> exit 2", rc)
    rc, _ = matrix(fake(""), "--cases", "nope")
    ck(rc == 2, "unknown case -> exit 2", rc)
    # a signal case whose ^C works (no prompt timeout) but is marked xfail -> XPASS
    keys = b"sleep 60\r" + T.NOPROMPT + b"\x03" + b"echo A2-2444-S\r"
    ok_log = "W5TYPE 0 port=23 keys=%d sent=%d timeouts=0 bursts=0 hung=0 lat=1\n" % (
        len(keys), len(keys))
    stub = fake(ok_log)
    # the response file the case reads: make the fake write it too
    pyp = stub[:-3] + ".py"
    with open(pyp, "w") as f:
        f.write("import sys\na = sys.argv[1:]\ni = a.index('--w5100-type')\n"
                "open(a[i + 3], 'wb').write(b'a2e0$ sleep 60\\r\\n^C\\r\\nwoz0$ echo A2-2444-S"
                "\\r\\nA2-2444-S\\r\\nwoz0$ ')\nsys.stdout.write(%r)\n" % ok_log)
    rc, js = matrix(stub, "--cases", "signal", "--xfail", "signal")
    ck(rc == 1 and js["cases"]["signal"]["verdict"] == "XPASS",
       "xfail case that passes -> XPASS, exit 1", (rc, js and js["cases"]))
    rc, js = matrix(stub, "--cases", "signal")
    ck(rc == 0 and js["verdict"] == "PASS", "the same case without --xfail -> PASS", rc)

print("test-a2-2444-typist-host: PASS=%d FAIL=%d" % (checks - len(failed), len(failed)))
sys.exit(1 if failed else 0)
