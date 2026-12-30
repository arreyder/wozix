#!/usr/bin/env python3
"""check-a2920-captures.py -- A2-920 checks over retained MAME captures.

Reads <rundir>/snaps/*.txt (one file per MAME screen capture, in order) and
judges the COPYIN_ENTRY-in-the-Language-Card run by *order-aware* rules: a
screen capture is a window of what is on the glass, so text repeats across
captures and `re.search` on a concatenation returns the oldest copy, not the
newest.  Every value check hangs off a marker index, and markers are matched
as whole lines with leading blanks allowed: lab-format output (LF-only) can
leave the console in a staircase.

The oracle for the copy path is the host's own cksum over the same bytes
(<host-expected.txt>, written by test-copyin-lc-mame.sh): /usr/bin/cksum is
the host's POSIX cksum, the algorithm cksum.s documents and verifies against,
so a single wrong byte anywhere in COPYIN fails the cksum comparison.

    check-a2920-captures.py <rundir> <host-expected.txt>
"""
import glob
import os
import re
import sys

WCFLAG = 65535            # wc.s: counters are 16-bit and SATURATE at $FFFF


def main():
    rundir = sys.argv[1] if len(sys.argv) > 1 else "."
    exp_path = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(rundir), "host-expected.txt")
    files = sorted(glob.glob(os.path.join(rundir, "snaps", "*.txt")))
    if not files:
        print("  FAIL no captures under %s/snaps" % rundir)
        return 1
    caps = [open(f, errors="replace").read().split("\n") for f in files]

    # --- the host's expected answers ---------------------------------------
    sizes, crc, sweep = {}, {}, []
    for line in open(exp_path):
        f = line.split()
        if not f:
            continue
        if f[0] == "SIZE":
            sizes[f[1]] = int(f[2])
        elif f[0] == "CK":
            crc[f[1]] = (int(f[2]), int(f[3]))
        elif f[0] == "SWEEP":
            sweep.append((f[1], int(f[2]), int(f[3])))
    if not sizes or not crc or not sweep:
        print("  FAIL host-expected.txt is incomplete (%s)" % exp_path)
        return 1

    bad_n = 0

    def ok(msg):
        print("  ok   " + msg)

    def bad(msg):
        nonlocal bad_n
        bad_n += 1
        print("  FAIL " + msg)

    def note(msg):
        print("  note " + msg)

    def first(pat, start=0):
        rx = re.compile(pat)
        for i in range(start, len(caps)):
            for l in caps[i]:
                if rx.search(l):
                    return i
        return None

    def between(pat, lo, hi, what):
        """first capture >= lo holding pat, which must also be <= hi"""
        if lo is None or hi is None:
            bad("%s: no window (markers missing)" % what)
            return None
        i = first(pat, start=lo)
        if i is None or i > hi:
            bad("%s: %s never appeared between the markers (%s)" % (what, pat, i))
            return None
        return i

    def pos(marker):
        return first(r"^\s*" + re.escape(marker) + r"\s*$")

    def all_lines(pat):
        rx = re.compile(pat)
        for c in caps:
            for l in c:
                if rx.search(l):
                    yield l.strip()

    # --- 1. the boot --------------------------------------------------------
    i_mount = first(r"^\s*\[ OK \] Mounted / \(minix v2, read-write\)\s*$")
    i_msh = first(r"^\s*\[ OK \] Starting /bin/msh\s*$")
    i_prompt = first(r"^\s*(?:msh|a2e0)\$ ")
    i_start = pos("A2920-START")
    if i_mount is None or i_msh is None or i_prompt is None:
        bad("the boot did not reach a live msh$ prompt (mount %s, /bin/msh %s, prompt %s)"
            % (i_mount, i_msh, i_prompt))
    elif not (i_mount < i_msh <= i_prompt <= (i_start if i_start is not None else len(caps))):
        bad("boot lines out of order (mount %s, /bin/msh %s, prompt %s, start %s)"
            % (i_mount, i_msh, i_prompt, i_start))
    else:
        ok("a2boot -> clean mount (capture %d) -> /bin/msh (%d) -> msh$ prompt (%d), then the script"
           % (i_mount, i_msh, i_prompt))

    # --- 2. every step marker, in order ------------------------------------
    names = ["A2920-%s" % n for n in ("START", "ID", "UNAME", "LSSLOT", "LSBLK", "FREE", "DF",
                                      "BIN", "BINL", "LS", "WC", "CKMSH", "CKMX", "TRUE",
                                      "SWEEPW", "SWEEPC", "TMP", "CRED", "RESV", "DONE")]
    seq = [pos(n) for n in names] + [first(r"^\s*System halted -- it is safe to reset\.\s*$")]
    labels = [n[6:].lower() for n in names] + ["halted"]
    missing = [labels[i] for i, v in enumerate(seq) if v is None]
    if missing:
        bad("steps never reached: %s" % ", ".join(missing))
    elif seq != sorted(seq) or len(set(seq)) != len(seq):
        bad("steps out of order: %s" % list(zip(labels, seq)))
    else:
        ok("all %d step markers in order (START..DONE, then the halt)" % len(seq))
    i = {n[6:].lower(): v for n, v in zip(names, seq)}

    # --- 3. the tools -------------------------------------------------------
    between(r"^\s*uid=0\(root\) gid=0\(root\) groups=0\(root\)\s*$", i["start"], i["id"],
            "id")
    between(r"^\s*Wozix apple2e 1\.0 1\.0 65c02\s*$", i["id"], i["uname"],
            "uname -a (uname.s: sysname nodename release version machine)")
    for pat, what in [
        (r"^\s*CPU      65C02\b.*$", "lsslot CPU"),
        (r"^\s*ROM      IIe enhanced \(\$FBB3=06 \$FBC0=E0\)\s*$", "lsslot ROM (read safely)"),
        (r"^\s*banks    \d+ total, \d+ free, \d+ lazy \(SYS_KSTAT\)\s*$", "lsslot banks"),
        (r"^\s*slot 2   Super Serial Card\s*$", "lsslot slot 2"),
        (r"^\s*slot 7   SmartPort\s*$", "lsslot slot 7"),
    ]:
        between(pat, i["uname"], i["lsslot"], what)
    for dev in ("s7d1", "s7d2"):
        between(r"^\s*/dev/%s Minix v2 .*32768 blocks \(512 B\)\s*$" % dev, i["lsslot"], i["lsblk"],
                "lsblk /dev/%s" % dev)
    between(r"^\s*ProcBanks: +\d+ +\d+ +\d+ +\d+ +\d+ +\(\d+/48 banks\)\s*$", i["lsblk"], i["free"],
            "free ProcBanks")
    between(r"^\s*Kernel:   OFT \d+/16 open, Pipes \d+/8 active\s*$", i["lsblk"], i["free"],
            "free Kernel line")
    between(r"^\s*/ 16384 \d+ \d+ \d+% /\s*$", i["free"], i["df"], "df / blocks")
    between(r"^\s*/ 1024 \d+ \d+ \d+%\s*$", i["free"], i["df"], "df / inodes")

    # --- 4. the two directory counts (a long pipe each) ---------------------
    for marker, lo, label in (("BIN", "df", "ls /bin | wc -l"),
                              ("BINL", "bin", "ls -l /bin | wc -l")):
        got = sorted(set(re.findall(r"%s=(\d+)" % marker, "\n".join(
            "\n".join(c) for c in caps))))
        if got == ["182"]:
            ok("%s = 182 (the unified tool set)" % label)
        else:
            between(r"^\s*%s=182\s*$" % marker, i[lo], i[marker.lower()], label)

    # --- 5. the big reads: cksum against the host's own value ---------------
    between(r"^\s*%d /bin/msh\s*$" % min(sizes["bin/msh"], WCFLAG), i["ls"], i["wc"],
            "wc -c /bin/msh")
    between(r"^\s*%d /boot/maux\s*$" % min(sizes["boot/maux"], WCFLAG), i["ls"], i["wc"],
            "wc -c /boot/maux (16-bit saturating at %d)" % WCFLAG)
    for nm in ("/bin/msh", "/boot/maux"):
        between(r"^.*%s\s*$" % re.escape(nm), i["binl"], i["ls"],
                "ls -l listed %s" % nm)
    between(r"^\s*%d %d /bin/msh\s*$" % crc["bin/msh"], i["wc"], i["ckmsh"],
            "cksum /bin/msh")
    between(r"^\s*%d %d /boot/maux\s*$" % crc["boot/maux"], i["ckmsh"], i["ckmx"],
            "cksum /boot/maux")

    # the big pair's own total: 46,425 + 87,040 = 133,465, 16-bit saturating
    big = sorted(set(l.split()[0] for c in caps[i["ls"]:(i["wc"] or len(caps)) + 1]
                     for l in c if re.match(r"^\s*\d+ total\s*$", l)))
    if big == [str(min(sizes["bin/msh"] + sizes["boot/maux"], WCFLAG))]:
        ok("wc -c /bin/msh /boot/maux totals %d (133,465 saturating at %d)"
           % (min(sizes["bin/msh"] + sizes["boot/maux"], WCFLAG), WCFLAG))
    else:
        bad("the big pair's wc total should be %d, saw %s"
            % (min(sizes["bin/msh"] + sizes["boot/maux"], WCFLAG), big or "nothing"))

    # --- 6. the length sweep ------------------------------------------------
    i_w0, i_w1 = i["sweepw"], i["sweepc"]
    i_c0, i_c1 = i["sweepc"], i["tmp"]
    for name, size, c in sweep:
        between(r"^\s*%d /root/%s\s*$" % (min(size, WCFLAG), name), i_w0, i_w1,
                "wc -c /root/%s" % name)
        between(r"^\s*%d %d /root/%s\s*$" % (c, size, name), i_c0, i_c1,
                "cksum /root/%s" % name)
    total = min(sum(s for _, s, _ in sweep), WCFLAG)
    got_total = sorted(set(l.split()[0] for c in caps[i_w0:(i_w1 or len(caps)) + 1]
                           for l in c if re.match(r"^\s*\d+ total\s*$", l)))
    # the big pair's 65535 total is still on the glass inside this window, so
    # membership is the check: the sweep's own total must be there too
    if str(total) in got_total:
        ok("the sweep's wc total line reads %d (16-bit saturating)" % total)
    else:
        bad("the sweep's wc total line should read %d, saw %s" % (total, got_total or "nothing"))

    # --- 7. the /tmp round trip --------------------------------------------
    if first(r"^\s*A2920-TMPWRITE\s*$", start=(i_c0 or 0)) is not None:
        ok("the guest wrote A2920-TMPWRITE into /tmp and cat read it back")
    else:
        bad("the /tmp write/read round trip never showed the file's contents")
    between(r"^\s*TMPLEFT=0\s*$", i_c0, i_c1, "TMPLEFT=0 (the unlinked file is gone)")

    # --- 8. the M9 surface and the halt ------------------------------------
    summaries = sorted(set(all_lines(r"^\S.*: \d+ checks, \d+ failed$")))
    if summaries:
        if any(re.search(r": \d+ checks, [1-9]\d* failed", s) for s in summaries):
            bad("a test summary reported failures: %s" % summaries)
        else:
            ok("credtest/resvtest summaries: %s" % "; ".join(summaries))
    else:
        bad("no 'N checks, M failed' summary at all")
    if any(re.search(r"^FAIL ", l) for l in all_lines(r"^FAIL ")):
        bad("a credtest/resvtest check line failed")
    else:
        ok("no 'FAIL name' line from credtest/resvtest")
    if first(r"^\s*resvtest: 8 checks, 0 failed\s*$") is None:
        bad("resvtest did not report '8 checks, 0 failed'")
    if first(r"^\s*credtest: \d+ checks, 0 failed\s*$") is None:
        bad("credtest did not report 'N checks, 0 failed'")

    noise = sorted(set(all_lines(r"(?i)^\s*(panic|PANIC|msh: oom|kdb:)")))
    if noise:
        bad("panic/oom noise on the glass: %s" % noise)
    else:
        ok("no panic/oom/kdb noise")
    hits = sorted(set(re.findall(r"cannot open (/root/s\d+)", "\n".join("\n".join(c) for c in caps))))
    if hits:
        bad("a sweep file could not be opened: %s" % hits)
    else:
        ok("every staged /root/sNN was openable")

    print("== A2-920 scorecard: %d checks failed ==" % bad_n)
    return 1 if bad_n else 0


if __name__ == "__main__":
    sys.exit(main())
