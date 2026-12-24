#!/usr/bin/env python3
"""check-a2-3525-inetd-event-sim.py -- A2-3525 bounded-event inetd evidence
on the shipped 65C02 card (HOST/sim).

The host bridge test drives the event relay through mock descriptors; this
gate boots the real workstation card in the vrEmu6502 full-system simulator
with the W5100 model and exercises the card-extracted `/bin/inetd` binary:

  concurrent  two clients hold sessions at once; a third client queued on the
              same port is refused (no LISTEN socket remains: W5HTTP 2
              connect=0 and no W5NET socket in state 0x14), with both first
              sessions still alive and their commands answered.
  relisten    `inetd --max-sessions 1 --direct` closes the listener at its cap
              after client 1, then reopens it after client 1's `exit`: client
              2 connects within 2 s and its command runs.
  peer-fin    an active telnet prompt gets a burst command and an immediate
              FIN (queued bytes behind FIN).  The bytes reach the shell and
              run (`/root/finq` is written) even though the server drains and
              closes within its bounded deadline.
  reap        after a telnet `exit`, the console `ps` file shows no zombie
              (`Z`) and no leftover session shell; inetd is still alive.
  quotas      the shipped binary rejects invalid `--max-sessions` /
              `--reserve-sockets` quotas (including 65536/65559 values that
              would wrap a 16-bit accumulator) and rejects out-of-range
              `inetd.conf` ports 65536/65559/99999 before binding.

usage: check-a2-3525-inetd-event-sim.py --sim SIM --sp SP.BIN --image CARD
        --root ROOT [--out DIR] [--cases a,b,c] [--json FILE]

Exit 0 = PASS, 1 = FAIL, 2 = setup error.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2_typist as T  # noqa: E402

CASES = ("concurrent", "relisten", "peer-fin", "reap", "quotas")
CYCLES_PER_S = T.CYCLES_PER_S


def plain(data):
    """Apple text (high-bit chars, $8D CR) -> ASCII LF lines."""
    return bytes((0x0A if c == 0x8D else (c & 0x7F)) for c in data)


def parse_w5http(log):
    res = {}
    for m in re.finditer(r"(?m)^W5HTTP (\d+) port=(\d+) connect=(\d+) first=(\d+) "
                         r"close=(\d+) bytes=(\d+)$", log):
        res[int(m.group(1))] = {
            "port": int(m.group(2)), "connect": int(m.group(3)),
            "first": int(m.group(4)), "close": int(m.group(5)),
            "bytes": int(m.group(6)),
        }
    return res


def parse_w5net(log):
    res = []
    for m in re.finditer(
            r"(?m)^W5NET (\d+) opens=(\d+) sr=([0-9A-Fa-f]{2}) sends=(\d+) "
            r"recvs=(\d+) fins=(\d+) sunk=(\d+) sum=(\d+) left=(\d+)$", log):
        res.append({"index": int(m.group(1)), "opens": int(m.group(2)),
                    "sr": int(m.group(3), 16), "sends": int(m.group(4)),
                    "recvs": int(m.group(5)), "fins": int(m.group(6)),
                    "sunk": int(m.group(7)), "sum": int(m.group(8)),
                    "left": int(m.group(9))})
    return res


def ps_rows(text):
    rows = []
    idx = text.rfind(" PID S BANK PPID")
    if idx < 0:
        return None
    for line in text[idx:].splitlines()[1:]:
        m = re.match(r"^\s*(\d+)\s+([A-Z])\s+([0-9A-F]+)\s+(\d+)\s+(\d+)\s+(\S.*?)\s*$",
                     line)
        if not m:
            if rows:
                break
            continue
        rows.append(m.groups())
    return rows


class Card:
    def __init__(self, tmp, args):
        self.tmp = tmp
        self.sim = str(args.sim)
        self.sp = str(args.sp)
        self.a2minix = str(Path(args.root) / "build/tools/a2minix")
        self.base = tmp / "base.hdv"
        shutil.copyfile(args.image, self.base)
        with self.base.open("rb") as f:
            (tmp / "boot").write_bytes(f.read(512))

    def copy(self, name):
        card = self.tmp / (name + ".hdv")
        shutil.copyfile(self.base, card)
        return card

    def put(self, host, path, mode="644", disk=None):
        subprocess.run([self.a2minix, "put", str(disk or self.base), str(host),
                        path, "--mode", mode], check=True)

    def read(self, image, path):
        r = subprocess.run([self.a2minix, "cat", str(image), path],
                           capture_output=True)
        return r.stdout if r.returncode == 0 else None

    def simrun(self, name, card, extra, max_cycles, timeout=300):
        saved = self.tmp / (name + "-after.hdv")
        logp = self.tmp / (name + ".log")
        cmd = [self.sim, str(self.tmp / "boot"), self.sp, str(card),
               "--mockingboard", "--max", str(max_cycles),
               "--w5100", "3", "--w5100-net"] + extra
        cmd += ["--save", str(saved)]
        with logp.open("w") as lg:
            p = subprocess.run(cmd, stdout=lg, stderr=subprocess.STDOUT,
                               timeout=timeout)
        if p.returncode != 0:
            raise RuntimeError("%s: sim rc=%d" % (name, p.returncode))
        return logp.read_text(errors="replace"), saved


def case_concurrent(card):
    c = card.copy("concurrent")
    d = card.tmp / "concurrent"
    d.mkdir(exist_ok=True)
    reqs = [
        (d / "req1", d / "res1", b"echo A2-3525-C1\r\n"),
        (d / "req2", d / "res2", b"echo A2-3525-C2\r\n"),
        (d / "req3", d / "res3", b"echo A2-3525-C3\r\nexit\r\n"),
    ]
    extra = []
    for req, res, data in reqs:
        req.write_bytes(data)
        extra += ["--w5100-http", "23", str(req), str(res)]
    log, _ = card.simrun("concurrent", c, extra, 100_000_000)
    http = parse_w5http(log)
    net = parse_w5net(log)
    r = [(d / "res1").read_bytes(), (d / "res2").read_bytes(),
         (d / "res3").read_bytes()]
    checks = [
        ("both client 1 and 2 connected and got replies",
         len(http) == 3 and http[0]["connect"] > 0 and http[1]["connect"] > 0 and
         http[0]["bytes"] > 0 and http[1]["bytes"] > 0),
        ("both concurrent shells ran their commands",
         b"A2-3525-C1\r\n" in r[0] and b"A2-3525-C2\r\n" in r[1] and
         b"a2e0$ " in r[0] and b"a2e0$ " in r[1]),
        ("both concurrent sessions remained open (overlap)",
         http[0]["close"] == 0 and http[1]["close"] == 0),
        ("third client was refused (no listener/socket accepted it)",
         len(http) == 3 and http[2]["connect"] == 0 and http[2]["bytes"] == 0 and
         not (d / "res3").read_bytes()),
        ("no W5100 socket is left in LISTEN state (no hidden queue)",
         len(net) == 4 and not any(s["sr"] == 0x14 for s in net) and
         sum(1 for s in net if s["sr"] == 0x17) == 2),
    ]
    return checks, {"http": http, "net": net}


def case_relisten(card):
    c = card.copy("relisten")
    cmdline = card.tmp / "noinetd"
    cmdline.write_text("noinetd\n")
    card.put(cmdline, "/boot/cmdline", disk=c)
    d = card.tmp / "relisten"
    d.mkdir(exist_ok=True)
    reqs = [(d / "req1", d / "res1", b"echo A2-3525-R1\r\nexit\r\n"),
            (d / "req2", d / "res2", b"echo A2-3525-R2\r\nexit\r\n")]
    extra = ["--on", "a2e0$",
             "inetd --max-sessions 1 --reserve-sockets 1 --direct "
             ">/root/inetd.log 2>&1 &\\r"]
    for req, res, data in reqs:
        req.write_bytes(data)
        extra += ["--w5100-http", "23", str(req), str(res)]
    log, _ = card.simrun("relisten", c, extra, 120_000_000)
    http = parse_w5http(log)
    net = parse_w5net(log)
    r = [(d / "res1").read_bytes(), (d / "res2").read_bytes()]
    c1 = http.get(0, {})
    c2 = http.get(1, {})
    checks = [
        ("client 1 and client 2 both ran their commands",
         len(http) == 2 and b"A2-3525-R1\r\n" in r[0] and
         b"A2-3525-R2\r\n" in r[1] and b"a2e0$ exit\r\n" in r[0] and
         b"a2e0$ exit\r\n" in r[1]),
        ("max-sessions 1 closed session 1 then reopened the listener",
         c1.get("close", 0) > 0 and c2.get("connect", 0) > c1.get("close", 0) and
         c2.get("connect", 0) <= c1.get("close", 0) + 2 * CYCLES_PER_S),
        ("second client closed after relisten", c2.get("close", 0) > 0 and
         c2.get("bytes", 0) > 0),
        ("listener is armed again after the sessions close",
         any(s["sr"] == 0x14 and s["opens"] >= 3 for s in net)),
    ]
    return checks, {"http": http, "close_to_connect_ms":
                    round(1000.0 * (c2.get("connect", 0) - c1.get("close", 0)) /
                          CYCLES_PER_S, 1) if c1 and c2 else None}


def case_peer_fin(card):
    c = card.copy("peer-fin")
    d = card.tmp / "peer-fin"
    d.mkdir(exist_ok=True)
    keys = T.BURST + b"echo A2-3525-FINQ >/root/finq\r" + T.END_BURST + T.NOPROMPT + T.HANGUP
    (d / "keys").write_bytes(keys)
    res = d / "res"
    log, saved = card.simrun(
        "peer-fin", c,
        ["--w5100-type", "23", str(d / "keys"), str(res), "0"],
        120_000_000)
    typ = T.parse_w5type(log).get(0)
    http = parse_w5http(log)
    net = parse_w5net(log)
    finq = card.read(saved, "/root/finq")
    checks = [
        ("client sent the burst command then FIN at an active prompt",
         typ is not None and typ["sent"] == len(keys) and typ["keys"] == len(keys) and
         typ["bursts"] == 1 and typ["hung"] and typ["timeouts"] == 0),
        ("the model observed the FIN (fins=1) with received data",
         bool(net) and net[0]["recvs"] >= 1 and net[0]["fins"] >= 1),
        ("the server drained and closed the session",
         bool(http) and http[0]["close"] > 0),
        ("queued bytes reached the shell: /root/finq was written",
         finq is not None and b"A2-3525-FINQ" in plain(finq)),
    ]
    return checks, {"w5type": typ and {k: typ[k] for k in
                                      ("keys", "sent", "timeouts", "bursts", "hung")},
                    "finq": finq and plain(finq).decode("latin1")}


def case_reap(card):
    c = card.copy("reap")
    d = card.tmp / "reap"
    d.mkdir(exist_ok=True)
    req, res = d / "req", d / "res"
    req.write_bytes(b"echo A2-3525-REAP\r\nexit\r\n")
    log, saved = card.simrun(
        "reap", c,
        ["--w5100-http", "23", str(req), str(res),
         "--on", "a2e0$", "echo READY\\r",
         "--on", "+25000000",
         'ps >/root/ps.txt; echo REA""PDONE\\r',
         "--until", "REAPDONE"],
        200_000_000)
    http = parse_w5http(log)
    ps = card.read(saved, "/root/ps.txt")
    rows = ps_rows(plain(ps).decode("latin1")) if ps is not None else None
    msh = [r for r in rows or [] if "msh" in r[5]]
    zombies = [r for r in rows or [] if r[1] == "Z"]
    checks = [
        ("the telnet session ran and exited",
         b"A2-3525-REAP\r\n" in res.read_bytes() and
         b"a2e0$ exit\r\n" in res.read_bytes() and
         bool(http) and http[0]["close"] > 0),
        ("ps ran after the session and parsed",
         rows is not None and len(rows) >= 4 and
         any("inetd" in r[5] for r in rows)),
        ("no zombie (Z) process remains", rows is not None and not zombies),
        ("no leftover session shell remains (2 console msh rows only)",
         len(msh) == 2),
    ]
    return checks, {"ps_rows": rows, "msh_rows": msh}


def case_quotas(card):
    c = card.copy("quotas")
    d = card.tmp / "quotas"
    d.mkdir(exist_ok=True)
    for port in (65536, 65559, 99999):
        conf = ("%d tcp /bin/msh -i" % port).encode()
        data = bytes(ch | 0x80 for ch in conf) + b"\x8d"
        p = d / ("bad%d.conf" % port)
        p.write_bytes(data)
        card.put(p, "/root/bad%d.conf" % port, disk=c)
    script = [
        "inetd --max-sessions 3 >/root/q1.out 2>&1", "echo $? >/root/q1.rc",
        "inetd --max-sessions 0 >/root/q2.out 2>&1", "echo $? >/root/q2.rc",
        "inetd --reserve-sockets 4 >/root/q3.out 2>&1", "echo $? >/root/q3.rc",
        "inetd --max-sessions 2 --reserve-sockets 3 >/root/q4.out 2>&1",
        "echo $? >/root/q4.rc",
        "inetd --reserve-sockets 65559 >/root/q5.out 2>&1", "echo $? >/root/q5.rc",
        "inetd --max-sessions 65536 >/root/q6.out 2>&1", "echo $? >/root/q6.rc",
        "inetd -f /root/bad65536.conf >/root/p1.out 2>&1", "echo $? >/root/p1.rc",
        "inetd -f /root/bad65559.conf >/root/p2.out 2>&1", "echo $? >/root/p2.rc",
        "inetd -f /root/bad99999.conf >/root/p3.out 2>&1", "echo $? >/root/p3.rc",
        'echo QT""DONE',
    ]
    sp = d / "qt.msh"
    sp.write_text("\n".join(script) + "\n")
    card.put(sp, "/etc/qt.msh", disk=c)
    log, saved = card.simrun(
        "quotas", c,
        ["--on", "a2e0$", "msh /etc/qt.msh\\r", "--until", "QTDONE"],
        150_000_000)
    checks = []
    data = {}
    for name, want in (
            ("q1", b"invalid --max-sessions 3"),
            ("q2", b"invalid --max-sessions/--reserve-sockets"),
            ("q3", b"invalid --max-sessions/--reserve-sockets"),
            ("q4", b"invalid --max-sessions/--reserve-sockets"),
            ("q5", b"invalid --reserve-sockets 65559"),
            ("q6", b"invalid --max-sessions 65536"),
            ("p1", b"bad port"), ("p2", b"bad port"), ("p3", b"bad port")):
        out = card.read(saved, "/root/%s.out" % name)
        rc = card.read(saved, "/root/%s.rc" % name)
        outp = plain(out or b"").decode("latin1")
        rct = plain(rc or b"").decode("latin1").strip()
        data[name] = {"rc": rct, "out": outp.strip()}
        checks.append(("%s rejects with rc 1 and %r" % (name, want.decode()),
                       rct == "1" and want.decode() in outp))
    return checks, data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", required=True)
    ap.add_argument("--sp", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("--out", default=None)
    ap.add_argument("--cases", default=",".join(CASES))
    ap.add_argument("--json", default=None)
    ap.add_argument("--timeout", type=int, default=900)
    args = ap.parse_args()
    cases = [c for c in args.cases.split(",") if c]
    if any(c not in CASES for c in cases):
        print("check-a2-3525-inetd-event-sim: unknown case (have %s)" %
              ",".join(CASES), file=sys.stderr)
        return 2
    for p in (args.sim, args.sp, args.image,
              str(Path(args.root) / "build/tools/a2minix")):
        if not os.path.exists(p):
            print("check-a2-3525-inetd-event-sim: missing %s" % p, file=sys.stderr)
            return 2
    if args.out:
        os.makedirs(args.out, exist_ok=True)
    tmp = Path(args.out) if args.out else Path(
        subprocess.check_output(["mktemp", "-d", "-p", "/tmp",
                                 "a2-3525-event-"]).decode().strip())
    card = Card(tmp, args)
    fn = {"concurrent": case_concurrent, "relisten": case_relisten,
          "peer-fin": case_peer_fin, "reap": case_reap, "quotas": case_quotas}
    report, bad, err, total = {}, [], [], 0
    for name in cases:
        try:
            checks, data = fn[name](card)
        except (RuntimeError, subprocess.TimeoutExpired, OSError) as e:
            print("check-a2-3525-inetd-event-sim: %s: setup error: %s" %
                  (name, e), file=sys.stderr)
            err.append(name)
            report[name] = {"verdict": "ERROR", "error": str(e)}
            continue
        ok = all(v for _, v in checks)
        total += len(checks)
        if not ok:
            bad.append(name)
        print("== %s: %s" % (name, "PASS" if ok else "FAIL"))
        for what, v in checks:
            print("  %s %s" % ("ok  " if v else "FAIL", what))
        print("  data: %s" % json.dumps(data, sort_keys=True, default=str))
        report[name] = {"verdict": "PASS" if ok else "FAIL",
                        "checks": [[w, bool(v)] for w, v in checks],
                        "data": data}
    verdict = "ERROR" if err else "FAIL" if bad else "PASS"
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"cases": report, "verdict": verdict,
                       "image": os.path.abspath(args.image)},
                      f, indent=2, sort_keys=True, default=str)
    print("check-a2-3525-inetd-event-sim: %s (%d checks)" % (verdict, total))
    if not args.out:
        shutil.rmtree(tmp, ignore_errors=True)
    return 2 if err else 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
