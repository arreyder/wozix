#!/usr/bin/env python3
"""A2-3119: native (patch 0043) /bin/sort and /bin/uniq on the workstation card.

Boots the actual maux-direct-workstation.hdv in the vrEmu6502 sim.c
harness (HOST, no MAME), stages byte-exact fixtures with a2minix, runs
the shipped guest /bin/sort and /bin/uniq (file, stdin redirect, and
pipe paths), extracts the outputs from the saved card, and asserts
exact stdout bytes and exit codes.

Encoding spec (explicit, per 65C02 Port & Command Promotion Standard):
  * Unix LF ($0A, also high-bit $8A) lines pass through.
  * Apple II CR ($8D or $0D) lines pass through; guest output is
    CR-terminated maux text, decoded (high bit masked, CR -> LF)
    by this harness exactly as the A2-3106 matrix decoded it.
  * CRLF is ONE line ending (no phantom blank line); mixed LF/CR/CRLF
    inputs normalize the same way.
  * Blank lines are records.  A final unterminated line is a record:
    both tools terminate every output line (sort and uniq alike).
  * Records >255 B and >512 B are not truncated (uniq LINEMAX 2047).
Native contract (differs from sbase): "sort FILE" with an unopenable
FILE prints to fd 2, skips it, still sorts the rest and exits 1;
uniq cannot-open and usage errors exit 2; "-" is a literal file
name in both tools (stdin = no file argument).

usage: check-a2-3119-workstation-uniq-sort-sim.py SIM SPROM CARD A2MINIX OUTDIR
"""
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SIM, SP, CARD, A2M, OUT = sys.argv[1:6]
OUT = Path(OUT)
OUT.mkdir(parents=True, exist_ok=True)
PROMPT = "a2e0$"
fails = []


def a2m(*args):
    r = subprocess.run([A2M, *args], capture_output=True)
    if r.returncode:
        raise SystemExit("a2minix %s failed: %s" % (args, r.stderr[-400:]))
    return r.stdout


def maux_decode(b):
    # guest stdout (fds 0-2) is maux text: high bit set, CR line ends
    return bytes(0x0A if (c & 0x7F) == 0x0D else (c & 0x7F) for c in b)


def run_case(case):
    """case: dict(name, fixtures={path: bytes}, steps=[(cmd, outfile,
    expected_bytes_or_None, expected_rc_or_None)]).  Returns failures."""
    name = case["name"]
    tag = re.sub(r"\W+", "-", name)
    img = OUT / (tag + ".hdv")
    boot = OUT / (tag + ".boot")
    shutil.copyfile(CARD, img)
    with open(CARD, "rb") as f, open(boot, "wb") as g:
        g.write(f.read(512))
    for path, data in case["fixtures"].items():
        host = OUT / (tag + "-" + os.path.basename(path))
        host.write_bytes(data)
        subprocess.run([A2M, "rm", str(img), path], capture_output=True)
        a2m("put", str(img), str(host), path, "--mode", "0644")
    args, wait = [], PROMPT
    for i, (cmd, _o, _e, _r) in enumerate(case["steps"], 1):
        args += ["--on", wait, "%s; echo E\"\"ND%d\\r" % (cmd, i)]
        wait = "END%d" % i
    args += ["--until", wait]
    r = subprocess.run([SIM, str(boot), SP, str(img), "--mockingboard",
                        "--settle", "12000000", "--max", str(case.get("max_cycles", 3000000000)),
                        *args, "--save", str(img)],
                       capture_output=True, timeout=1200)
    out = r.stdout.decode("latin-1")
    bad = []
    if r.returncode:
        return ["%s: sim rc=%d tail=%s" % (name, r.returncode,
                                           r.stderr.decode("latin-1")[-300:])]
    screen = [l.rstrip() for l in re.findall(r"(?m)^SCREEN +\d+\|(.*)$", out)]
    for i, (_cmd, outfile, expected, exprc) in enumerate(case["steps"], 1):
        if expected is not None:
            try:
                got = a2m("cat", str(img), outfile)
            except SystemExit:
                got = None
            got = maux_decode(got) if got is not None else None
            if got != expected:
                bad.append("%s step%d %s: bytes got=%r want=%r" %
                           (name, i, outfile, got, expected))
        if exprc is not None:
            try:
                raw = maux_decode(a2m("cat", str(img), "/root/rc%d" % i)).decode("latin-1")
                m = re.search(r"\d+", raw)
                gotrc = m.group(0) if m else raw.strip()
            except SystemExit:
                gotrc = "?"
            if gotrc != str(exprc):
                bad.append("%s step%d rc: got=%s want=%s" %
                           (name, i, gotrc, exprc))
    if case["steps"] and case["steps"][-1][3] is not None:
        try:
            a2m("cat", str(img), "/root/rc%d" % len(case["steps"]))
        except SystemExit:
            bad.append("%s: last rc file missing; screen tail=%s" %
                       (name, screen[-5:]))
    return bad


def step(cmd, out, expected, rc):
    return (cmd, out, expected, rc)


def rcstep(i):
    return "echo $? >/root/rc%d" % i


CASES = []
def case(name, fixtures, steps, max_cycles=3000000000):
    # steps: list of (cmd_without_rc, outfile, expected, expected_rc)
    full = []
    for i, (cmd, out, exp, rc) in enumerate(steps, 1):
        out_i = out if out != "/root/o" else "/root/o%d" % i
        cmd_i = cmd.replace("/root/o", out_i) if out_i != out else cmd
        full.append((cmd_i + "; " + rcstep(i), out_i, exp, rc))
    CASES.append({"name": name, "fixtures": fixtures, "steps": full,
                  "max_cycles": max_cycles})


# --- sort: LF, CR/high-bit, CRLF, mixed, blank, unterminated, long ---
case("sort-lf", {"/root/f": b"b\na\nb\nc\n"},
     [("sort /root/f >/root/o", "/root/o", b"a\nb\nb\nc\n", 0)])
case("sort-cr-highbit", {"/root/f": b"\xe2\x8d\xe1\x8d\xe2\x8d"},
     [("sort /root/f >/root/o", "/root/o", b"a\nb\nb\n", 0)])
case("sort-crlf", {"/root/f": b"b\r\na\r\nb\r\n"},
     [("sort /root/f >/root/o", "/root/o", b"a\nb\nb\n", 0)])
case("sort-lf-highbit", {"/root/f": b"\xe2\x8a\xe1\x8a\xe2\x8a"},
     [("sort /root/f >/root/o", "/root/o", b"a\nb\nb\n", 0)])
case("sort-crlf-blank", {"/root/f": b"b\r\n\r\na\r\n"},
     [("sort /root/f >/root/o", "/root/o", b"\na\nb\n", 0)])
case("sort-mixed", {"/root/f": b"b\na\rb\r\nc\n"},
     [("sort /root/f >/root/o", "/root/o", b"a\nb\nb\nc\n", 0)])
case("sort-blank", {"/root/f": b"\n\na\n\n"},
     [("sort /root/f >/root/o", "/root/o", b"\n\n\na\n", 0)])
case("sort-unterminated", {"/root/f": b"b\na"},
     [("sort /root/f >/root/o", "/root/o", b"a\nb\n", 0)])
case("sort-empty", {"/root/f": b""},
     [("sort /root/f >/root/o", "/root/o", b"", 0)])
longx = b"x" * 300 + b"m\n"
longy = b"y" * 600 + b"a\n"
case("sort-long", {"/root/f": longy + longx + longx},
     [("sort /root/f >/root/o", "/root/o", longx + longx + longy, 0)])
case("sort-flags", {"/root/f": b"10\n2\n-3\n10\n"},
     [("sort -n /root/f >/root/o", "/root/o", b"-3\n2\n10\n10\n", 0),
      ("sort -n -u /root/f >/root/o", "/root/o", b"-3\n2\n10\n", 0),
      ("sort -r /root/f >/root/o", "/root/o", b"2\n10\n10\n-3\n", 0)])
case("sort-check", {"/root/f": b"a\nb\n", "/root/g": b"b\na\n"},
     [("sort -c /root/f", "/root/o", None, 0),
      ("sort -c /root/g", "/root/o", None, 1)])
case("sort-stdin-pipe", {"/root/f": b"b\na\n"},
     [("sort </root/f >/root/o", "/root/o", b"a\nb\n", 0),
      ("cat /root/f | sort >/root/o", "/root/o", b"a\nb\n", 0)])
case("sort-outfile", {"/root/f": b"b\na\n"},
     [("sort -o /root/o /root/f", "/root/o", b"a\nb\n", 0)])
case("sort-errors", {},
     [("sort /root/nope >/root/o 2>/root/e", "/root/o", b"", 1),
      ("sort -Z >/root/o 2>/root/e", "/root/o", b"", 2)])


# --- uniq ---
case("uniq-lf", {"/root/f": b"a\na\nb\na\n"},
     [("uniq /root/f >/root/o", "/root/o", b"a\nb\na\n", 0)])
case("uniq-cr-highbit", {"/root/f": b"\xe2\x8d\xe2\x8d\xe1\x8d"},
     [("uniq /root/f >/root/o", "/root/o", b"b\na\n", 0)])
case("uniq-crlf-mixed", {"/root/f": b"a\r\na\ra\n"},
     [("uniq /root/f >/root/o", "/root/o", b"a\n", 0)])
case("uniq-blank", {"/root/f": b"a\n\na\n\n"},
     [("uniq /root/f >/root/o", "/root/o", b"a\n\na\n\n", 0)])
case("uniq-unterminated", {"/root/f": b"b\na"},
     [("uniq /root/f >/root/o", "/root/o", b"b\na\n", 0)])
case("uniq-empty", {"/root/f": b""},
     [("uniq /root/f >/root/o", "/root/o", b"", 0)])
case("uniq-long", {"/root/f": longx + longx + longy},
     [("uniq /root/f >/root/o", "/root/o", longx + longy, 0)])
case("uniq-flags", {"/root/f": b"a\na\nb\n"},
     [("uniq -c /root/f >/root/o", "/root/o",
       b"    2 a\n    1 b\n", 0),
      ("uniq -d /root/f >/root/o", "/root/o", b"a\n", 0),
      ("uniq -u /root/f >/root/o", "/root/o", b"b\n", 0)])
case("uniq-skip", {"/root/f": b"a x\nb x\nc y\n"},
     [("uniq -f 1 /root/f >/root/o", "/root/o", b"a x\nc y\n", 0)])
case("uniq-stdin-pipe", {"/root/f": b"a\na\nb\n"},
     [("uniq </root/f >/root/o", "/root/o", b"a\nb\n", 0),
      ("cat /root/f | uniq >/root/o", "/root/o", b"a\nb\n", 0)])
case("uniq-outfile", {"/root/f": b"a\na\n"},
     [("uniq /root/f /root/o", "/root/o", b"a\n", 0)])
case("uniq-errors", {},
     [("uniq /root/nope >/root/o 2>/root/e", "/root/o", b"", 2),
      ("uniq -Z >/root/o 2>/root/e", "/root/o", b"", 2)])

# --- 2000-line / >=16 KiB stress (in-arena sort; uniq streaming) ---
perm = sorted(range(2000), key=lambda i: (i * 7919) % 2000)
stress_in = b"".join(b"line%04d\n" % i for i in perm)
assert len(stress_in) >= 16384
stress_sorted = b"".join(b"line%04d\n" % i for i in range(2000))
case("sort-stress2000", {"/root/f": stress_in},
     [("sort /root/f >/root/o", "/root/o", stress_sorted, 0)],
     max_cycles=20000000000)
dup_in = b"".join(b"line%04d\n" % i for i in range(2000) for _ in range(3))
case("uniq-stress2000", {"/root/f": dup_in},
     [("uniq /root/f >/root/o", "/root/o", stress_sorted, 0)],
     max_cycles=20000000000)
mid_in = b"".join(b"line%04d\n" % i for i in range(50) for _ in range(3))
mid_sorted = b"".join(b"line%04d\n" % i for i in range(50))
case("uniq-mid1350", {"/root/f": mid_in},
     [("uniq /root/f >/root/o", "/root/o", mid_sorted, 0)],
     max_cycles=3000000000)
case("sort-mid1350", {"/root/f": mid_in},
     [("sort /root/f >/root/o", "/root/o", b"".join(b"line%04d\n" % i for i in range(50) for _ in range(3)), 0)],
     max_cycles=3000000000)
case("sort-stress-pipe", {"/root/f": stress_in},
     [("cat /root/f | sort >/root/o", "/root/o", stress_sorted, 0)],
     max_cycles=20000000000)

checks = 0
_filt = os.environ.get("A2_3119_FILTER")
if _filt:
    CASES = [c for c in CASES if _filt in c["name"]]
with concurrent.futures.ThreadPoolExecutor(4) as ex:
    for bad in ex.map(run_case, CASES):
        for b in bad:
            print("BAD", b)
            fails.append(b)
for c in CASES:
    checks += sum(1 for s in c["steps"] if s[2] is not None)
    checks += sum(1 for s in c["steps"] if s[3] is not None)
print("cases=%d checks=%d fails=%d" % (len(CASES), checks, len(fails)))
sys.exit(1 if fails else 0)


