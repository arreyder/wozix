#!/usr/bin/env python3
"""A2-925: score a retained hardening-soak run at 0 MAME boots.

usage: check-a2925-captures.py RUNDIR

Reads the screen transcript (ordered markers, short values, the prompt-level
free/ps leak check), the guest log extracted from the card (the 50-file cksum
list and the telemetry sections), the bank-59 soft-stack dump, the extracted
/bin/msh and the two download copies, the mock server's payload and its
request log, and the gateway log.  Every host-side value check is recomputed
here with /usr/bin/cksum.

Two guest conventions are handled explicitly:
  * shell `>`/`>>` text output carries the console's bit-7/CR encoding
    (`v5\n` -> F6 B5 8D); the churn oracle applies the same transform, and
    the log/stack files are stripped by the harness before this reads them.
  * `cp` writes raw bytes, so /root/dl{1,2}.bin are the exact download bytes;
    the checker accepts the payload as-is or bit-7/CR encoded and says which.
"""
import os
import re
import subprocess
import sys


def read(path, binary=False):
    try:
        with open(path, "rb" if binary else "r", errors=None if binary else "replace") as f:
            return f.read()
    except OSError:
        return b"" if binary else ""


def host_cksum(data):
    """POSIX cksum (crc, size) from the host oracle."""
    r = subprocess.run(["/usr/bin/cksum"], input=data, capture_output=True)
    crc, size = r.stdout.split()[:2]
    return int(crc), int(size)


def enc(data):
    """The console text encoding guest shell redirects apply: LF -> CR, then
    every byte gets bit 7 (verified against a churn file on the card)."""
    return bytes((0x0D if b == 0x0A else b) | 0x80 for b in data)


def dec(data):
    """Strip the same encoding back off."""
    return bytes((0x0A if b == 0x8D else b & 0x7F) for b in data)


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

    def note(self, what, detail=""):
        print("note %s%s" % (what, ("  [%s]" % detail) if detail else ""))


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


def ps_rows_at(text, marker):
    """Parse the ps listing that follows the last `marker` before the end."""
    idx = text.rfind(marker)
    if idx < 0:
        return None
    rows = []
    for line in text[idx:].splitlines()[1:]:
        m = re.match(r"^\s*(\d+)\s+([A-Z])\s+([0-9A-F]+)\s+(\d+)\s+(\S.*?)\s*$", line)
        if not m:
            if rows:
                break
            continue
        rows.append(m.groups())
    return rows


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

    print("check-a2925: %s (%d capture lines)" % (rd, tr.count("\n")))

    def val(pat, text=tr, cast=None):
        m = first(pat, text)[1]
        if not m:
            return None
        v = m.group(1)
        return cast(v) if cast else v

    # ---- boot ------------------------------------------------------------
    sc.check("[ OK ] Mounted / (minix v2, read-write)" in tr,
             "the card mounted / read-write at boot")
    sc.check("WARNING: / was not unmounted cleanly" not in tr,
             "no dirty-volume warning")
    sc.check(not re.search(r"(?i)panic|kernel fault|unhandled trap", tr),
             "no kernel panic in any capture")
    sc.check("[ OK ] Starting /bin/msh" in tr, "init started /bin/msh")

    pos = 0
    for name, pat in ORDER:
        at, _ = first(pat, tr, pos)
        sc.check(at is not None, "marker %s (in order)" % name,
                 "capture offset %d" % (at if at is not None else -1))
        if at is None:
            break
        pos = at

    # ---- nested msh ------------------------------------------------------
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

    # ---- 50x churn -------------------------------------------------------
    chunks = [val(r"^CHUNK-%d=(\d+)$" % n, cast=int) for n in range(5)]
    sc.check(chunks == [10] * 5, "all five churn chunks created 10 files",
             "chunks=%s" % chunks)
    sc.check(val(r"^CHURN-CREATED=(\d+)$", cast=int) == 50, "50 files created")
    sc.check(val(r"^CHURN-RENAMED=(\d+)$", cast=int) == 50,
             "50 files moved into the new directory (rename)")
    sc.check(val(r"^CHURN-COPIED=(\d+)$", cast=int) == 50,
             "the directory tree copied recursively (50 files)")
    sc.check(val(r"^CHURN-LEFT=(\d+)$", cast=int) is not None,
             "the churn tree was listed before removal",
             "entries=%s" % val(r"^CHURN-LEFT=(\d+)$"))
    sc.check(first(r"^CHURN-DONE$", tr)[1] is not None,
             "the churn tree was removed (rm -rf)")

    # the host oracle: every cksum line must match /usr/bin/cksum of the
    # console-encoded "v<i>\n"
    lines = re.findall(r"^(\d+) (\d+) (/tmp/soak/sub/(?:f(\d+)|renamed0))$", guest, re.M)
    good, wrong, seen = 0, [], set()
    for crc, size, path, idx in lines:
        i = int(idx) if idx else 0
        want = host_cksum(enc(b"v%d\n" % i))
        seen.add(i)
        if (int(crc), int(size)) == want:
            good += 1
        else:
            wrong.append("%s got %s/%s want %s" % (path, crc, size, want))
    sc.check(len(lines) == 50, "the guest logged 50 churn cksums", "%d lines" % len(lines))
    sc.check(not wrong, "every churn cksum matches the host oracle (console-encoded)",
             "%d/%d good%s" % (good, len(lines), ("; " + wrong[0]) if wrong else ""))
    sc.check(len(seen) == 50 and min(seen) == 0 and max(seen) == 49,
             "the 50 cksums cover v0..v49 (the rename included)")

    dfb0, dfb1 = val(r"^BASE-DFB=(.*)$"), val(r"^CHURN-AFTER-DFB=(.*)$")
    dfi0, dfi1 = val(r"^BASE-DFI=(.*)$"), val(r"^CHURN-AFTER-DFI=(.*)$")
    sc.check(dfb0 is not None and dfb0 == dfb1,
             "df blocks returned to the pre-churn line (zero leaked blocks)", "%r" % dfb1)
    sc.check(dfi0 is not None and dfi0 == dfi1,
             "df inodes returned to the pre-churn line (zero leaked inodes)", "%r" % dfi1)

    # ---- concurrent serial + disk ---------------------------------------
    sc.check(val(r"^PING-RC=(\d+)$", cast=int) == 0, "ping exited 0")
    sc.check(first(r"^PING 127\.0\.0\.1$", tr)[1] is not None,
             "the ping header names 127.0.0.1")
    sc.check(first(r"^64 bytes: seq=\d+ time=\d+ ms$", tr)[1] is not None,
             "a ping probe returned a numeric RTT")
    sc.check(val(r"^HTTP1-RC=(\d+)$", cast=int) == 0, "the first httpget exited 0")
    sc.check(val(r"^HTTP2-RC=(\d+)$", cast=int) == 0, "the second httpget exited 0")

    payload = read(os.path.join(rd, "a2925-payload.bin"), binary=True)
    msh_bin = read(os.path.join(rd, "msh.bin"), binary=True)
    want_msh = host_cksum(msh_bin) if msh_bin else None
    for n in (1, 2):
        raw = read(os.path.join(rd, "dl%d.bin" % n), binary=True)
        form = ("exact" if raw and raw == payload else
                "console-encoded" if raw and dec(raw) == payload else None)
        sc.check(form is not None,
                 "download %d is the mock payload (bytes, %s)" % (n, form or "mismatch"),
                 "%d B vs %d B payload" % (len(raw), len(payload)))
        if form:
            sc.note("download %d arrived %s" % (n, form),
                    "cksum %s" % (host_cksum(raw),))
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
    irqs, ovr, drops = ((int(ssc.group(1)), int(ssc.group(2)), int(ssc.group(3)))
                        if ssc else (None, None, None))
    sc.check(irqs is not None and irqs > 0,
             "the serial IRQ path serviced bytes (irqs > 0)", "irqs=%s" % irqs)
    sc.check(ovr == 0, "zero serial overruns", "overruns=%s" % ovr)
    sc.check(drops == 0, "zero serial drops", "drops=%s" % drops)
    cmdreg = first(r"^  command \$[0-9A-F]+: (.*)$", tr)[1]
    if cmdreg:
        sc.note("the 6551 command register after the session", cmdreg.group(1))

    reqs = re.findall(r"^.*serve req:.*status (\d+)$", netgw, re.M)
    sc.check(len(reqs) >= 4, "the gateway served the soak's requests",
             "%d requests" % len(reqs))
    sc.check(reqs and all(s == "1" for s in reqs),
             "every gateway request succeeded (status 1)",
             ",".join(sorted(set(reqs))))
    gets = re.findall(r"^GET /a2925\.bin 200 (\d+)$", mock, re.M)
    sc.check(len(gets) == 2, "the mock HTTP server served both downloads",
             "%d GETs" % len(gets))

    # ---- rename probes (evidence for the -o finding) ---------------------
    sc.check(val(r"^REN-MV-RC=(\d+)$", cast=int) == 0,
             "a same-directory rename of a shell-created file succeeded")
    sc.check(first(r"^ren$", tr)[1] is not None, "the renamed file still reads")
    sc.note("httpget -o probe", "HTTP3-RC=%s REN3-RC=%s"
            % (val(r"^HTTP3-RC=(\d+)$"), val(r"^REN3-RC=(\d+)$")))

    # ---- bank-59 soft stack ---------------------------------------------
    data = {}
    for m in re.finditer(r"^([0-9A-F]{4}):((?: [0-9A-F]{2})+)", stack, re.M):
        addr = int(m.group(1), 16)
        for i, b in enumerate(m.group(2).split()):
            data[addr + i] = int(b, 16)
    have = [data.get(a) for a in range(0xBCD0, 0xBE00)]
    sc.check(all(v is not None for v in have),
             "the bank-59 soft stack dumped completely ($BCD0-$BDFF)",
             "%d bytes" % sum(1 for v in have if v is not None))
    low = next((0xBCD0 + i for i, b in enumerate(have) if b), None)
    used = (0xC000 - low) if low is not None else 0
    sc.check(0 < used <= 800,
             "the bank's soft stack touched %d of 1024 bytes (limit 800)" % used,
             "first nonzero at $%04X" % low if low else "never used")
    sc.check(1024 - used >= 20,
             "soft-stack headroom is at least 20 bytes", "%d bytes free" % (1024 - used))
    sc.check(first(r"^STACK-RC=0$", tr)[1] is not None, "mem exited 0")

    # ---- telemetry and the prompt-level leak check -----------------------
    sc.check(re.search(r"^procs ", guest, re.M) is not None,
             "vmstat telemetry was captured (procs line)")
    sc.check("ProcBanks:" in guest, "free telemetry was captured (ProcBanks)")
    sc.check("maux 65C02" in guest, "iostat telemetry was captured")

    base_used = val(r"^ProcBanks:\s+\d+\s+(\d+)\s+", guest, cast=int)
    all_used = re.findall(r"^ProcBanks:\s+\d+\s+(\d+)\s+", tr, re.M)
    prompt_used = int(all_used[-1]) if all_used else None
    sc.check(prompt_used is not None and base_used is not None and prompt_used <= base_used,
             "proc banks at the prompt are back to the baseline (free)",
             "baseline=%s prompt=%s" % (base_used, prompt_used))
    rows = ps_rows_at(tr, " PID S BANK PPID COMMAND")
    if rows is None:
        sc.check(False, "the prompt-level ps listing was captured")
    else:
        msh_rows = [r for r in rows if r[4].split()[0] == "msh"]
        zombies = [r for r in rows if r[1] == "Z"]
        sc.check(len(msh_rows) == 1 and not zombies,
                 "one shell at the prompt, no leaked/zombie processes (ps)",
                 "rows=%s" % [("%s %s" % (r[1], r[4])) for r in rows])

    print("check-a2925: %d checks, %d failed" % (sc.n, sc.bad))
    print("check-a2925: " + ("PASS" if sc.bad == 0 else "FAIL"))
    return 1 if sc.bad else 0


if __name__ == "__main__":
    sys.exit(main())
