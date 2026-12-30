#!/usr/bin/env python3
"""A2-937: judge the unified workstation card's one-boot MAME run.

Reads the retained run directory (transcript.txt, markers.log, dl1.bin,
dl2.bin, payload.bin, netgw.log, mock.log, a2937.relay.log, x11.json,
fixtures.log, guest-dmesg.txt, summary.txt, postrun.txt) and scores it.
The transcript is a screen scrape: markers are matched as indented whole
lines in capture order (a capture is a window, not a log), and value checks
use the *first* occurrence so the same string cannot satisfy two steps.

usage: check-a2937-captures.py RUNDIR
"""
import json
import os
import re
import subprocess
import sys

PAD_COLS = 48
RATE_PREFIXES = ("syscalls ", "disk r/w ")
PAYLOAD = 960


def read(path, binary=False):
    try:
        if binary:
            with open(path, "rb") as f:
                return f.read()
        with open(path, "r", errors="replace") as f:
            return f.read()
    except OSError:
        return b"" if binary else ""


def enc_console(data):
    """The guest file encoding: LF -> CR, then bit 7 set on every byte (A2-716)."""
    return bytes((0x0D if b == 0x0A else b) | 0x80 for b in data)


def dec_console(data):
    """Inverse: strip bit 7 first, then CR -> LF (the guest writes $8D)."""
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F) for b in data)


def posix_cksum(data):
    """The guest cksum(1) value: CRC-32 (poly 0x04C11DB7) then the length."""
    table = []
    for i in range(256):
        c = i << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if c & 0x80000000 else (c << 1) & 0xFFFFFFFF
        table.append(c)
    crc = 0
    for b in data:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ table[((crc >> 24) ^ b) & 0xFF]
    n = len(data)
    while n:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ table[((crc >> 24) ^ (n & 0xFF)) & 0xFF]
        n >>= 8
    return crc ^ 0xFFFFFFFF


class Score:
    def __init__(self):
        self.passed = 0
        self.failed = 0

    def check(self, cond, name, detail=""):
        if cond:
            self.passed += 1
            print("ok   %s%s" % (name, ("  [%s]" % detail) if detail else ""))
        else:
            self.failed += 1
            print("FAIL %s%s" % (name, ("  [%s]" % detail) if detail else ""))
        return bool(cond)

    def note(self, name, detail=""):
        print("note %s%s" % (name, ("  [%s]" % detail) if detail else ""))


def main():
    if len(sys.argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    rd = sys.argv[1]
    tr = read(os.path.join(rd, "transcript.txt"))
    lines = tr.splitlines()
    sc = Score()

    def first(pattern, text=None, flags=re.M):
        m = re.search(pattern, tr if text is None else text, flags)
        if not m:
            return None
        return (tr if text is None else text)[:m.start()].count("\n")

    def all_lines(pattern, text=None):
        out, last = [], None
        for m in re.finditer(pattern, tr if text is None else text, re.M):
            if m.group(0) != last:
                out.append(m.group(0))
                last = m.group(0)
        return out

    # ------------------------------------------------------------- 1. markers
    mark_names = ["boot-prompt", "boot-ok"] + ["s%02d" % i for i in range(1, 17)] + [
        "part1", "n01", "n02", "n03", "n04", "net-done", "x01", "x02", "x11-done", "halted"]
    mark_res = {
        "boot-prompt": r"^(?:msh|a2e0)\$ ", "boot-ok": r"^A2937-BOOT-OK$",
        "part1": r"^A2937-PART1-DONE$", "net-done": r"^A2937-NET-DONE$",
        "x11-done": r"^A2937-X11-DONE$",
        "halted": r"^System halted -- it is safe to reset\.$",
    }
    for n in mark_names:
        mark_res.setdefault(n, "^%s$" % n.upper())
    idx = {}
    for n in mark_names:
        idx[n] = first(mark_res[n])
    missing = [n for n in mark_names if idx[n] is None]
    if missing:
        sc.check(False, "all %d markers present" % len(mark_names), "missing %s" % missing)
    else:
        order = [idx[n] for n in mark_names]
        sc.check(order == sorted(order) and len(set(order)) == len(order),
                 "all %d markers in order" % len(mark_names),
                 "frames %s" % [idx[n] for n in ("boot-prompt", "boot-ok", "halted")])

    # ------------------------------------------------------------- 2. boot
    boot = [r"^\[ OK \] Mounted / \(minix v2, read-write\)$",
            r"^\[ OK \] Console: 80 columns$",
            r"^\[ OK \] Slots: 2:serial 7:smartport$",
            r"^\[ OK \] Starting /bin/msh$",
            r"^\[ OK \] Cleared /tmp and /var/run$",
            r"^\[ OK \] Services \(/etc/rc\.conf\)$",
            r"^Wozix on Minix v2, booted directly: no ProDOS\.$"]
    got = [first(p) for p in boot]
    sc.check(all(v is not None for v in got),
             "the kernel and /etc/rc status lines and the motd are on the glass",
             "%d/%d" % (sum(1 for v in got if v is not None), len(boot)))
    fails = all_lines(r"^\[FAIL\].*$")
    sc.check(not fails, "nothing printed [FAIL]", "; ".join(fails[:3]))
    oom = all_lines(r"^msh: oom$")
    sc.check(not oom, "msh never ran out of heap", "; ".join(oom[:2]))

    # ------------------------------------------------------------- 3. driver
    # /var/log/dmesg is maux text (bit 7 + CR): strip the encoding first
    dmesg = dec_console(read(os.path.join(rd, "guest-dmesg.txt"), binary=True)).decode("latin-1")
    drv = re.search(r"^\[ OK \] Driver nsc: (.+)$", dmesg, re.M)
    sc.check(drv is not None and "no clock found" in drv.group(1),
             "nsc.drv loaded by __init and reported (no DS1216E in MAME)",
             drv.group(1) if drv else "no [ OK ] Driver nsc line in /var/log/dmesg")
    sc.check(re.search(r"^\[FAIL\] Driver", dmesg, re.M) is None,
             "no driver was rejected")
    sc.check(re.search(r"^Wozix 1\.0 \(maux 65C02\)", dmesg, re.M) is not None,
             "/var/log/dmesg carries the direct boot banner")
    sc.check(re.search(r"^\[ OK \] Driver nsc: (.+)$", tr, re.M) is not None,
             "the guest's `dmesg | grep Driver` showed it on the console")

    # ------------------------------------------------------------- 4. smoke
    uname = all_lines(r"^Wozix apple2e 1\.0 1\.0 65c02$")
    sc.check(bool(uname), "uname -a: Wozix apple2e 1.0 1.0 65c02", uname[:1])
    cpu = first(r"^CPU      65C02\b.*$")
    rom = first(r"^ROM      IIe enhanced \(\$FBB3=06 \$FBC0=E0\)$")
    banks = first(r"^banks    \d+ total, \d+ free, \d+ lazy \(SYS_KSTAT\)$")
    slot2 = first(r"^slot 2   Super Serial Card$")
    slot7 = first(r"^slot 7   SmartPort$")
    slot3 = first(r"^slot 3   internal 80-column ROM \(not scanned\)$")
    if None in (cpu, rom, banks, slot2, slot7, slot3):
        sc.check(False, "lsslot: CPU, ROM, banks and slots 2/3/7",
                 "cpu=%s rom=%s banks=%s s2=%s s3=%s s7=%s" % (cpu, rom, banks, slot2, slot3, slot7))
    else:
        sc.check(cpu < rom < banks < slot2 < slot3 < slot7,
                 "lsslot: CPU, ROM, banks and slots 2/3/7 in order")
    names = ("none", "Super Serial Card", "SmartPort", "internal 80-column ROM (not scanned)",
             "Uthernet II (W5100)")
    raw_slots = [m.group(0) for m in re.finditer(r"^slot \d   (\S.*)$", tr, re.M)
                 if m.group(1) in names]
    slots = []
    for m in re.finditer(r"^slot (\d)   (\S.*)$", tr, re.M):
        if m.group(2) in names and (m.group(1), m.group(2)) not in slots:
            slots.append((m.group(1), m.group(2)))
    sc.note("lsslot slot lines", "; ".join("slot %s %s" % t for t in sorted(slots)))
    sc.check(not any("Uthernet" in s or "W5100" in s for s in raw_slots),
             "the W5100 probe found no Uthernet in MAME (no false positive)")
    lsblk = all_lines(r"^/dev/s7d1 Minix v2\s+\(no label\)\s+16 MiB\s+32768 blocks \(512 B\)$")
    sc.check(bool(lsblk), "lsblk: /dev/s7d1 Minix v2, 32768 blocks (512 B)", lsblk[:1])
    sc.check(first(r"^ProcBanks: +\d+[KMG]? +\d+[KMG]? +\d+[KMG]? +\d+[KMG]? +\d+[KMG]? +\(\d+/\d+ banks\)$") is not None,
             "free: ProcBanks pool with the (n/48 banks) pair")
    sc.check(first(r"^Kernel:   OFT \d+/\d+ open, Pipes \d+/\d+ active$") is not None,
             "free: kernel OFT and pipe counts")
    sc.check(first(r"^/ \d+ \d+ \d+ \d+% /$") is not None,
             "df /: the Minix v2 block values line")
    sc.check(first(r"^/ \d+ \d+ \d+ \d+%$") is not None,
             "df /: the inode line")
    sc.check(first(r"^procs -----------memory\(KiB\)---------- ------io------ ----system---- ----cpu----$") is not None
             and first(r"^\s*\d+\s+\d+\s+\d+\s+\d+\s+\d+\s+\d+\s+\d+\s+\d+") is not None,
             "vmstat: header and a data row")
    sc.check(first(r"^Wozix 65C02  \(ProDOS block devices:.*$") is not None
             and first(r"^avg-cpu\(meas\): .*$") is not None,
             "iostat: the device list and the measured CPU row")
    sc.check(first(r"^\s*up \d+:\d\d:\d\d,\s+\d+ procs .*$") is not None,
             "uptime: the up time, process and timer line")
    sc.check(first(r"^BIN=184$") is not None,
             "lsx -l /bin | wc -l = 184 (the unified tool set)")
    sc.check(first(r"^PIPE=3$") is not None, "a three-stage pipeline returned 3 lines")
    sc.check(first(r"^ARITH=42$") is not None, "shell arithmetic returned 42")
    sc.check(first(r"^TMPLEFT=0$") is not None, "a /tmp write/read/remove left /tmp empty")

    # ------------------------------------------------------------- 5. clock
    i_noclk = first(r"^date: no valid clock reading$")
    i_set = first(r"^2026-12-12 20:00$")
    i_s14 = idx.get("s14")
    i_stamp = first(r"^.*(?:2026-12-12 20:0\d|Dec 12 20:0\d).*a2937-clock$")
    if i_noclk is None or i_set is None or i_s14 is None:
        sc.check(False, "the clock: refused unset, then set",
                 "noclk=%s set=%s s14=%s" % (i_noclk, i_set, i_s14))
    else:
        sc.check(i_noclk < i_s14 <= i_set, "the clock: refused unset, then set to 2026-12-12 20:00",
                 "noclk=%d set=%d" % (i_noclk, i_set))
    sc.check(i_stamp is not None, "ls -l stamped the new file with the set clock")

    # ------------------------------------------------------------- 6. network
    states = []
    for m in re.finditer(r"^\s*serial\s+irqs=(\d+) overruns=(\d+) drops=(\d+)\s*$", tr, re.M):
        v = tuple(int(g) for g in m.groups())
        if not states or states[-1] != v:
            states.append(v)
    if len(states) < 2:
        sc.check(False, "sscstat before and after the traffic", "states=%s" % states)
    else:
        sc.check(states[-1][1] == 0 and states[-1][2] == 0,
                 "sscstat after the traffic: overruns=0 drops=0",
                 "irqs %d -> %d, overruns %d, drops %d" % (states[0][0], states[-1][0],
                                                           states[-1][1], states[-1][2]))
        sc.check(states[-1][0] > states[0][0],
                 "the serial IRQ counter moved with the traffic",
                 "+%d" % (states[-1][0] - states[0][0]))
    sc.check(first(r"^PING-RC=0$") is not None, "ping 127.0.0.1 exited 0")
    sc.check(first(r"^HTTP1-RC=0$") is not None and first(r"^HTTP2-RC=0$") is not None,
             "both httpget downloads exited 0")
    payload = read(os.path.join(rd, "payload.bin"), binary=True)
    sc.check(len(payload) == PAYLOAD, "the mock payload is %d bytes" % PAYLOAD,
             "%d" % len(payload))
    # download 1 goes through `httpget -o` (the tool writes the file itself,
    # raw): the acceptance is byte-exact.  Download 2 goes through the shell's
    # `>` redirect, which writes maux text (bit 7 + CR, A2-925): it is accepted
    # in either form, with the form named, and its oracle follows the form.
    for n in (1, 2):
        raw = read(os.path.join(rd, "dl%d.bin" % n), binary=True)
        form = ("exact" if raw == payload else
                "console-encoded" if raw and dec_console(raw) == payload else None)
        if n == 1:
            sc.check(form == "exact", "download 1 (-o) is the mock payload byte-exact",
                     "%d B vs %d payload%s" % (len(raw), len(payload),
                                               "" if form != "console-encoded" else " (console-encoded)"))
        else:
            sc.check(form in ("exact", "console-encoded"),
                     "download 2 (shell redirect) is the mock payload in %s form" %
                     (form or "neither"),
                     "%d B vs %d payload" % (len(raw), len(payload)))
            if form == "console-encoded":
                sc.note("download 2 arrived console-encoded",
                        "the shell's `>` writes maux text; the bytes decode exactly")
        want = posix_cksum(payload) if form != "console-encoded" else posix_cksum(enc_console(payload))
        m = re.search(r"^(\d+) (\d+) /root/a2937-dl%d\.bin$" % n, tr, re.M)
        sc.check(m is not None and int(m.group(1)) == want and int(m.group(2)) == len(payload),
                 "the guest cksum of download %d matches the host oracle (%s)" % (n, form or "?"),
                 "guest %s host %d" % ((m.group(1), m.group(2)) if m else "missing", want))
    gw = read(os.path.join(rd, "netgw.log"))
    reqs = re.findall(r"^.*serve req: pid \d+ seq \d+ cmd (\w) conn \d+ reply_len \d+ status (\d+)$", gw, re.M)
    bad = sorted({s for _, s in reqs if s not in ("1", "136")})
    sc.check(reqs and not bad, "every gateway request ended 1 or 136 (StEOF)",
             "statuses %s" % sorted({s for _, s in reqs}))
    sc.check(sum(1 for c, _ in reqs if c == "O") >= 2, "the gateway opened both downloads",
             "%d O requests" % sum(1 for c, _ in reqs if c == "O"))
    mock = read(os.path.join(rd, "mock.log"))
    gets = re.findall(r"^GET /a2937\.bin 200 (\d+)$", mock, re.M)
    sc.check(len(gets) == 2 and all(int(g) == PAYLOAD for g in gets),
             "the mock served exactly two %d-byte GETs" % PAYLOAD, "gets=%s" % gets)
    relay = read(os.path.join(rd, "a2937.relay.log"))
    ev = []
    for line in relay.splitlines():
        p = line.split()
        if len(p) == 3 and p[1] == "b2c":
            try:
                ev.append((int(p[0]), int(p[2])))
            except ValueError:
                pass
    ev.sort()
    nbytes = sum(n for _, n in ev)
    sc.check(nbytes >= 2 * PAYLOAD, "the relay saw both downloads' reply bytes on the wire",
             "%d bytes in %d events" % (nbytes, len(ev)))
    gaps = [(ev[i][0] - ev[i - 1][0]) / 1e6 for i in range(1, len(ev))]
    min_gap = min(gaps) if gaps else -1
    sc.check(min_gap >= 0.3,
             "window 1: no two reply bytes were contiguous (min gap %.3f ms)" % min_gap)
    sc.note("relay b2c", "%d events, %d bytes, sizes %s, min gap %.3f ms" %
            (len(ev), nbytes, sorted({n for _, n in ev}), min_gap))

    # ------------------------------------------------------------- 7. xsysmon
    xf = re.search(r"^XSYSMON OK (\d+) frames\s*$", tr, re.M)
    sc.check(xf is not None and int(xf.group(1)) >= 1, "xsysmon drew frames",
             (xf.group(1) + " frame(s)") if xf else "no XSYSMON OK line")
    sc.check(first(r"^XSYSMON-RC=0$") is not None, "xsysmon exited 0")
    try:
        x11 = json.load(open(os.path.join(rd, "x11.json")))
    except (OSError, ValueError):
        x11 = {}
    sc.check(bool(x11.get("create_window")) and bool(x11.get("map_window")) and
             bool(x11.get("create_gc")) and x11.get("bad_ids", 1) == 0 and
             x11.get("errors", 1) == 0 and x11.get("image_text8", 0) >= 5,
             "the X11 mock recorded CreateWindow/MapWindow/CreateGC/ImageText8 with 0 errors",
             "win=%s gc=%s text=%s bad=%s err=%s" % (len(x11.get("create_window", [])),
                                                     len(x11.get("create_gc", [])),
                                                     x11.get("image_text8"),
                                                     x11.get("bad_ids"), x11.get("errors")))
    fixlog = read(os.path.join(rd, "fixtures.log"))
    rows, short = [], []
    for m in re.finditer(r"x11 ImageText8 (b'.*?'|b\".*?\")$", fixlog, re.M):
        try:
            s = eval(m.group(1))
        except (SyntaxError, ValueError):
            continue
        text = s.decode("latin-1")
        if text.startswith(RATE_PREFIXES):
            rows.append(text)
            if len(text) < PAD_COLS:
                short.append(text.rstrip())
    sc.check(len(rows) >= 2, "the mock saw the padded rate rows", "%d rows" % len(rows))
    sc.check(rows and all(len(r) == PAD_COLS for r in rows),
             "every rate row is exactly %d cells" % PAD_COLS,
             ("widths=%s" % sorted({len(r) for r in rows})) if rows else "")
    if rows:
        sc.note("rate rows", "%d, content widths %s padded to %d" %
                (len(rows), sorted({len(r.rstrip()) for r in rows}), PAD_COLS))

    # ------------------------------------------------------------- 8. closure
    summary = read(os.path.join(rd, "summary.txt")).strip()
    sc.check("why=all markers seen" in summary, "the run stopped on the halt, not a cap", summary)
    post = read(os.path.join(rd, "postrun.txt"))
    sc.check("fsck.minix rc 0" in post, "fsck.minix -f after the run",
             [l for l in post.splitlines() if "fsck" in l][:2])
    sc.check("a2minix fsck rc 0" in post, "a2minix fsck after the run")
    sc.check("block0 identical" in post, "block 0 unchanged against the pin")

    print("check-a2937: %d checks, %d failed" % (sc.passed + sc.failed, sc.failed))
    print("check-a2937: %s" % ("PASS" if sc.failed == 0 else "FAIL"))
    return 0 if sc.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
