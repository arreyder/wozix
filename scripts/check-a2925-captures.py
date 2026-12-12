#!/usr/bin/env python3
"""A2-925: score a retained hardening-soak run at 0 MAME boots.

usage: check-a2925-captures.py RUNDIR

Reads the screen transcript (ordered markers and short values), the guest log
extracted from the card (/root/soak-a2925.log: the 50-file cksum list and the
telemetry sections), the bank-59 soft-stack dump (/root/stack59.txt), the
extracted /bin/msh, the mock server's payload and its request log, and the
gateway log.  Every host-side value check is recomputed here with
/usr/bin/cksum, so a guest self-check can never answer for a run.
"""
import os
import re
import subprocess
import sys


def read(path):
    try:
        with open(path, "r", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def host_cksum(data):
    """POSIX cksum (crc, size) from the host oracle."""
    r = subprocess.run(["/usr/bin/cksum"], input=data, capture_output=True)
    crc, size = r.stdout.split()[:2]
    return int(crc), int(size)


def first(pat, text, start=0):
    m = re.search(pat, text[start:], re.M)
    return (m.start() + start, m) if m else (None, None)


class Score:
    def __init__(self):
        self.bad = 0
        self.n = 0

    def ok(self, what, detail=""):
        self.n += 1
        print("ok   %s%s" % (what, ("  [%s]" % detail) if detail else ""))

    def check(self, cond, what, detail=""):
        if cond:
            self.ok(what, detail)
        else:
            self.n += 1
            self.bad += 1
            print("FAIL %s%s" % (what, ("  [%s]" % detail) if detail else ""))


ORDER = [
    ("boot prompt", r"^msh\$ "),
    ("soak begin", r"^SOAK-BEGIN$"),
    ("nest begin", r"^NEST-BEGIN$"),
    ("nest level 3 done", r"^NEST-LEVEL-3-DONE$"),
    ("nest done", r"^NEST-DONE$"),
    ("churn begin", r"^CHURN-BEGIN$"),
    ("churn created", r"^CHURN-CREATED=50$"),
    ("churn done", r"^CHURN-DONE$"),
    ("net begin", r"^NET-BEGIN$"),
    ("net done", r"^NET-DONE$"),
    ("stack done", r"^STACK-DONE$"),
    ("telem done", r"^TELEM-DONE$"),
    ("soak end", r"^SOAK-END$"),
    ("clean halt", r"^System halted -- it is safe to reset\.$"),
]


def main():
    if len(sys.argv) != 2:
        print(__doc__.strip().splitlines()[2], file=sys.stderr)
        return 2
    rd = sys.argv[1]
    sc = Score()
    tr = read(os.path.join(rd, "transcript.txt"))
    guest = read(os.path.join(rd, "guest.log"))
    stack = read(os.path.join(rd, "stack59.txt"))
    netgw = read(os.path.join(rd, "netgw.log"))
    mock = read(os.path.join(rd, "mock.log"))

    print("check-a2925: %s (%d captures)" % (rd, tr.count("\n")))

    # ---- boot ------------------------------------------------------------
    sc.check("[ OK ] Mounted / (minix v2, read-write)" in tr,
             "the card mounted / read-write at boot")
    sc.check("WARNING: / was not unmounted cleanly" not in tr,
             "no dirty-volume warning")
    sc.check(not re.search(r"(?i)panic|kernel fault|unhandled trap", tr),
             "no kernel panic in any capture")
    sc.check("[ OK ] Starting /bin/msh" in tr, "init started /bin/msh")

    # ---- ordered markers -------------------------------------------------
    pos = 0
    for name, pat in ORDER:
        at, _ = first(pat, tr, pos)
        sc.check(at is not None, "marker %s (in order)" % name,
                 "capture offset %d" % (at if at is not None else -1))
        if at is None:
            break
        pos = at

    # ---- nested msh ------------------------------------------------------
    def val(pat, text=tr, cast=None):
        at, m = first(pat, text)
        if not m:
            return None
        v = m.group(1)
        return cast(v) if cast else v

    seq = ["NEST-LEVEL-1", "NEST-LEVEL-2", "NEST-LEVEL-3", "N3-C7-RC=7",
           "NEST-LEVEL-3-DONE", "N3-RC=0", "NEST-LEVEL-2-DONE", "N2-RC=0",
           "NEST-LEVEL-1-DONE", "N1-RC=0", "C3-RC=3", "CMD-RC=0",
           "NEST-VAR=soakenv", "NEST-DONE", "P2-RC=0", "P3-RC=0", "P4-RC=0"]
    p = 0
    missing = []
    for s in seq:
        at, _ = first(r"^" + re.escape(s) + r"$", tr, p)
        if at is None:
            missing.append(s)
        else:
            p = at
    sc.check(not missing, "the nested-msh levels ran in order with their exit codes",
             ",".join(missing) if missing else "levels 1-3, -c rc 7/3/0, var propagated")
    sc.check(not re.search(r"^NEST-.*-BAD$", tr, re.M), "no nested BAD line")
    missing_rc = [rc for rc in ("P2-RC=0", "P3-RC=0", "P4-RC=0")
                  if first(r"^%s$" % re.escape(rc), tr)[1] is None]
    sc.check(not missing_rc, "every soak phase script exited 0",
             ",".join(missing_rc) if missing_rc else "churn/net/stack phases")

    oenv, nenv = val(r"^OUTER-ENVC=(\d+)$", cast=int), val(r"^NEST-ENVC=(\d+)$", cast=int)
    sc.check(oenv is not None and oenv == nenv,
             "the nested msh sees the same environment count",
             "outer=%s nested=%s" % (oenv, nenv))
    for name in ("PATH", "HOME"):
        o = val(r"^OUTER-%s=(.*)$" % name)
        n = val(r"^NEST-%s=(.*)$" % name)
        sc.check(o is not None and o == n,
                 "the nested msh sees the same %s" % name,
                 "outer=%r nested=%r" % (o, n))

    base_pb = val(r"^BASE-PB=(.*)$")
    nest_pb = val(r"^NEST-AFTER-PB=(.*)$")
    sc.check(base_pb is not None and base_pb == nest_pb,
             "no leaked proc banks after the nested mshes (free ProcBanks line)",
             "%r" % nest_pb)
    base_ps = val(r"^BASE-PS=(\d+)$", cast=int)
    nest_ps = val(r"^NEST-AFTER-PS=(\d+)$", cast=int)
    sc.check(base_ps is not None and base_ps == nest_ps,
             "ps lists the same shell count after the nested mshes",
             "before=%s after=%s" % (base_ps, nest_ps))

    # ---- 50x churn -------------------------------------------------------
    sc.check(val(r"^CHURN-CREATED=(\d+)$", cast=int) == 50, "50 files created")
    sc.check(val(r"^CHURN-RENAMED=(\d+)$", cast=int) == 50,
             "50 files moved into the new directory (rename)")
    sc.check(val(r"^CHURN-COPIED=(\d+)$", cast=int) == 50,
             "the directory tree copied recursively (50 files)")
    sc.check(val(r"^CHURN-LEFT=(\d+)$", cast=int) is not None,
             "the churn tree was listed before removal",
             "entries=%s" % val(r"^CHURN-LEFT=(\d+)$"))
    sc.check("CHURN-DONE" in tr, "the churn tree was removed (rm -rf)")

    # the host oracle: every cksum line must match /usr/bin/cksum of "v<i>\n"
    lines = re.findall(r"^(\d+) (\d+) (/tmp/soak/sub/(?:f(\d+)|renamed0))$", guest, re.M)
    good = 0
    wrong = []
    seen = set()
    for crc, size, path, idx in lines:
        i = int(idx) if idx else 0
        want = host_cksum(b"v%d\n" % i)
        seen.add(i)
        if (int(crc), int(size)) == want:
            good += 1
        else:
            wrong.append("%s got %s/%s want %s" % (path, crc, size, want))
    sc.check(len(lines) == 50, "the guest logged 50 churn cksums", "%d lines" % len(lines))
    sc.check(not wrong, "every churn cksum matches the host oracle",
             "%d/%d good%s" % (good, len(lines), ("; " + wrong[0]) if wrong else ""))
    sc.check(len(seen) == 50 and min(seen) == 0 and max(seen) == 49,
             "the 50 cksums cover v0..v49 (the rename included)")

    dfb0 = val(r"^BASE-DFB=(.*)$")
    dfb1 = val(r"^CHURN-AFTER-DFB=(.*)$")
    dfi0 = val(r"^BASE-DFI=(.*)$")
    dfi1 = val(r"^CHURN-AFTER-DFI=(.*)$")
    sc.check(dfb0 is not None and dfb0 == dfb1,
             "df blocks returned to the pre-churn line (zero leaked blocks)", "%r" % dfb1)
    sc.check(dfi0 is not None and dfi0 == dfi1,
             "df inodes returned to the pre-churn line (zero leaked inodes)", "%r" % dfi1)

    # ---- concurrent serial + disk ---------------------------------------
    sc.check(val(r"^PING-RC=(\d+)$", cast=int) == 0, "ping exited 0")
    sc.check(re.search(r"^PING 127\.0\.0\.1$", tr, re.M) is not None,
             "the ping header names 127.0.0.1")
    sc.check(re.search(r"^64 bytes: seq=\d+ time=\d+ ms$", tr, re.M) is not None,
             "a ping probe returned a numeric RTT")
    sc.check(val(r"^HTTP1-RC=(\d+)$", cast=int) == 0, "the first httpget exited 0")
    sc.check(val(r"^HTTP2-RC=(\d+)$", cast=int) == 0, "the second httpget exited 0")

    payload = open(os.path.join(rd, "a2925-payload.bin"), "rb").read() \
        if os.path.exists(os.path.join(rd, "a2925-payload.bin")) else b""
    msh_bin = open(os.path.join(rd, "msh.bin"), "rb").read() \
        if os.path.exists(os.path.join(rd, "msh.bin")) else b""
    want_dl = host_cksum(payload) if payload else None
    want_msh = host_cksum(msh_bin) if msh_bin else None
    for n in (1, 2):
        m = first(r"^DL%d-CK=(\d+) (\d+)" % n, tr)[1]
        pair = (int(m.group(1)), int(m.group(2))) if m else None
        sc.check(pair is not None and pair == want_dl,
                 "download %d matches the mock payload (host oracle)" % n,
                 "guest=%s host=%s" % (pair, want_dl))
    ms = first(r"^MSH-CK=(\d+) (\d+)", tr)[1]
    cp = first(r"^COPY-CK=(\d+) (\d+)", tr)[1]
    ms = (int(ms.group(1)), int(ms.group(2))) if ms else None
    cp = (int(cp.group(1)), int(cp.group(2))) if cp else None
    sc.check(ms is not None and ms == want_msh,
             "the card's /bin/msh matches the extracted image (host oracle)",
             "guest=%s host=%s" % (ms, want_msh))
    sc.check(cp is not None and cp == ms, "the copy has the same cksum as the source")
    sc.check(first(r"^COPY-OK$", tr)[1] is not None,
             "cmp says the copy is byte-identical")
    sc.check(val(r"^LSX-COUNT=(\d+)$", cast=int) == 182,
             "lsx -l /bin still lists 182 tools")

    ssc = first(r"^  serial  irqs=(\d+) overruns=(\d+) drops=(\d+)$", tr)[1]
    irqs, ovr, drops = (int(ssc.group(1)), int(ssc.group(2)), int(ssc.group(3))) if ssc else (None, None, None)
    sc.check(irqs is not None and irqs > 0,
             "the serial IRQ path serviced bytes (irqs > 0)", "irqs=%s" % irqs)
    sc.check(ovr == 0, "zero serial overruns", "overruns=%s" % ovr)
    sc.check(drops == 0, "zero serial drops", "drops=%s" % drops)
    sc.check(re.search(r"command \$[0-9A-F]+: .*RxIRQ on", tr) is not None,
             "the 6551 command register has RxIRQ on")

    reqs = re.findall(r"^.*serve req:.*status (\d+)$", netgw, re.M)
    sc.check(len(reqs) >= 4, "the gateway served the soak's requests",
             "%d requests" % len(reqs))
    sc.check(reqs and all(s == "1" for s in reqs),
             "every gateway request succeeded (status 1)",
             ",".join(sorted(set(reqs))))
    gets = re.findall(r"^GET /a2925\.bin 200 (\d+)$", mock, re.M)
    sc.check(len(gets) == 2, "the mock HTTP server served both downloads",
             "%d GETs" % len(gets))

    # ---- bank-59 soft stack ---------------------------------------------
    data = {}
    for m in re.finditer(r"^([0-9A-F]{4}):((?: [0-9A-F]{2})+)", stack, re.M):
        addr = int(m.group(1), 16)
        for i, b in enumerate(m.group(2).split()):
            data[addr + i] = int(b, 16)
    have = [data.get(a) for a in range(0xBC00, 0xC000)]
    sc.check(all(v is not None for v in have),
             "the bank-59 soft stack dumped completely (1024 bytes)",
             "%d bytes" % sum(1 for v in have if v is not None))
    low = next((i for i, b in enumerate(have) if b), 1024)
    used = 1024 - low
    sc.check(0 < used <= 800,
             "the bank's soft stack touched %d of 1024 bytes (limit 800)" % used)
    sc.check(1024 - used >= 20,
             "soft-stack headroom is at least 20 bytes", "%d bytes free" % (1024 - used))
    sc.check(first(r"^STACK-RC=0$", tr)[1] is not None, "mem exited 0")

    # ---- telemetry -------------------------------------------------------
    sc.check(re.search(r"^procs ", guest, re.M) is not None,
             "vmstat telemetry was captured (procs line)")
    sc.check("ProcBanks:" in guest, "free telemetry was captured (ProcBanks)")
    sc.check("maux 65C02" in guest, "iostat telemetry was captured")

    print("check-a2925: %d checks, %d failed" % (sc.n, sc.bad))
    print("check-a2925: " + ("PASS" if sc.bad == 0 else "FAIL"))
    return 1 if sc.bad else 0


if __name__ == "__main__":
    sys.exit(main())
