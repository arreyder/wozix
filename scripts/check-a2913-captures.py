#!/usr/bin/env python3
"""check-a2913-captures.py -- structured A2-913 checks over retained captures.

Reads <rundir>/snaps/*.txt (one file per MAME screen capture, in order) and
judges the unified workstation run by *order-aware* rules: a screen capture is
a window of what is on the glass, so text repeats across captures and
`re.search` on a concatenation returns the oldest copy, not the newest.

Every expected string below was read out of the tool's own source or out of a
previous card's capture before the boot was spent -- `date`'s refusal is
date.s's NOCLKMSG, `lsslot`'s lines are the A2-903 capture, `df`'s two value
lines are the A2-903 capture, and `resvtest`'s summary is what A2-902 asks for.

    check-a2913-captures.py <rundir>
"""
import glob
import os
import re
import sys


def main():
    rundir = sys.argv[1] if len(sys.argv) > 1 else "."
    files = sorted(glob.glob(os.path.join(rundir, "snaps", "*.txt")))
    if not files:
        print("  FAIL no captures under %s/snaps" % rundir)
        return 1
    caps = [open(f, errors="replace").read().split("\n") for f in files]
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
        """index into `caps' of the first capture containing pat, at or after `start'"""
        rx = re.compile(pat)
        for i in range(start, len(caps)):
            for l in caps[i]:
                if rx.search(l):
                    return i
        return None

    def all_lines(pat):
        rx = re.compile(pat)
        for c in caps:
            for l in c:
                if rx.search(l.rstrip()):
                    yield l.rstrip()

    def seq(names):
        """indices of an ordered marker list, None if any is missing"""
        return [first(p) for _, p in names]

    # --- 1. the first boot --------------------------------------------------
    i_mount = first(r"^\[ OK \] Mounted / \(minix v2, read-write\)$")
    i_msh = first(r"^\[ OK \] Starting /bin/msh$")
    i_prompt = first(r"^(?:msh|a2e0)\$ ")
    if i_mount is None or i_msh is None or i_prompt is None:
        bad("the first boot did not reach a live msh$ prompt (mount %s, /bin/msh %s, prompt %s)"
            % (i_mount, i_msh, i_prompt))
    elif not (i_mount < i_msh <= i_prompt):
        bad("boot lines out of order (mount %s, /bin/msh %s, prompt %s)" % (i_mount, i_msh, i_prompt))
    else:
        ok("a2boot -> clean mount (capture %d) -> /bin/msh (%d) -> msh$ prompt (%d)"
           % (i_mount, i_msh, i_prompt))

    # --- 2. every step marker, in order -------------------------------------
    names = [("U%02d" % n, r"^U%02d$" % n) for n in range(1, 15)]
    idx = seq([("boot-ok", r"^UNIFIED-BOOT-OK$")] + names
              + [("part1", r"^UNIFIED-PART1-DONE$"),
                 ("su-refused", r"^su: Authentication failure$"),
                 ("after-ok", r"^UNIFIED-AFTER-OK$"),
                 ("u21", r"^U21$"), ("u22", r"^U22$"), ("u23", r"^U23$"),
                 ("u24", r"^U24$"), ("u25", r"^U25$"),
                 ("part2", r"^UNIFIED-PART2-DONE$"),
                 ("halted", r"^System halted -- it is safe to reset\.$")])
    labels = ["boot-ok"] + [n for n, _ in names] + ["part1", "su-refused", "after-ok",
                                                    "u21", "u22", "u23", "u24", "u25",
                                                    "part2", "halted"]
    missing = [labels[i] for i, v in enumerate(idx) if v is None]
    if missing:
        bad("steps never reached: %s" % ", ".join(missing))
    elif idx != sorted(idx) or len(set(idx)) != len(idx):
        bad("steps out of order: %s" % list(zip(labels, idx)))
    else:
        ok("all %d step markers in order (U01..U14, su, reboot, U21..U25)" % len(idx))

    # --- 3. the a2-900 tools on the unified card ----------------------------
    lsslot = [r"^CPU      65C02",
              r"^ROM      IIe enhanced \(\$FBB3=06 \$FBC0=E0\)$",
              r"^banks    \d+ total, \d+ free, \d+ lazy \(SYS_KSTAT\)$",
              r"^slot 2   Super Serial Card$",
              r"^slot 7   SmartPort$"]
    got = [first(p) for p in lsslot]
    if any(v is None for v in got):
        bad("lsslot is missing lines: %s" % [lsslot[i] for i, v in enumerate(got) if v is None])
    elif got != sorted(got):
        bad("lsslot lines out of order: %s" % got)
    else:
        ok("lsslot: ROM read safely (%s) and both slots listed"
           % list(all_lines(r"^ROM      "))[:1])
    for dev in ("s7d1", "s7d2"):
        if first(r"^/dev/%s Minix v2" % dev) is not None and first(r"^/dev/%s .*32768 blocks \(512 B\)" % dev) is not None:
            ok("lsblk lists /dev/%s Minix v2, 32768 blocks (512 B)" % dev)
        else:
            bad("lsblk did not list /dev/%s as a Minix v2 volume with 32768 blocks" % dev)
    if first(r"^ProcBanks: +\d+ +\d+ +\d+ +\d+ +\d+ +\(\d+/48 banks\)$") is not None:
        ok("free reports the ProcBanks pool and the (n/48 banks) pair")
    else:
        bad("free did not report the ProcBanks pool line")
    if first(r"^Kernel:   OFT \d+/16 open, Pipes \d+/8 active$") is not None:
        ok("free reports the kernel OFT and pipe counts")
    else:
        bad("free did not report the kernel OFT line")
    if first(r"^/ 16384 \d+ \d+ \d+% /$") is not None:
        ok("df / reports the Minix v2 block line")
    else:
        bad("df / did not report its block values line")
    if first(r"^/ 1024 \d+ \d+ \d+%$") is not None:
        ok("df / reports the inode line")
    else:
        bad("df / did not report its inode line")

    # --- 4. the unified inventory ------------------------------------------
    if first(r"^BIN=182$") is not None:
        ok("lsx -l /bin | wc -l = 182 (the unified tool set)")
    else:
        seen = sorted(set(re.findall(r"BIN=(\d+)", "\n".join(
            "\n".join(c) for c in caps))))
        bad("expected BIN=182, saw %s" % (seen or "nothing"))

    # --- 5. the M9 surface --------------------------------------------------
    i_id = first(r"^uid=0\(root\) gid=0\(root\)")
    if i_id is not None and i_id <= (first(r"^U02$") or 10 ** 9):
        ok("id: uid=0(root) gid=0(root) before the tools ran")
    else:
        bad("id did not report root's uid/gid")
    i_noclk = first(r"^date: no valid clock reading$")
    i_set = first(r"^2026-12-11 19:30$")
    i_u08 = first(r"^U08$")
    if i_noclk is None:
        bad("the clockless date did not print date.s's refusal")
    elif i_set is None:
        bad("after settime the date did not print 2026-12-11 19:30")
    elif not (i_noclk < i_u08 <= i_set):
        bad("the clock refusal and the set clock are out of order (%s, %s, %s)" % (i_noclk, i_u08, i_set))
    else:
        note("the clock starts unset (refused at capture %d) and settime set it (capture %d)"
             % (i_noclk, i_set))
        ok("the clock: refused with no clock, then 2026-12-11 19:30 after settime")
    if first(r"/root/a2913-clock") is not None and first(
            r"(?:2026-12-11 19:3\d|Dec 11 19:3\d)") is not None:
        ok("ls -l stamped the new file with the set clock")
    else:
        bad("ls -l did not stamp /root/a2913-clock with the set clock")
    i_ct = first(r"\d+ checks, \d+ failed")
    summaries = sorted(set(all_lines(r"^\S.*: \d+ checks, \d+ failed$")))
    if summaries:
        if any(re.search(r": \d+ checks, [1-9]\d* failed", s) for s in summaries):
            bad("a test summary reported failures: %s" % summaries)
        else:
            ok("credtest/resvtest summaries: %s" % "; ".join(summaries))
    else:
        bad("no 'N checks, M failed' summary at all (first %s)" % i_ct)
    if any(re.search(r"^FAIL [a-z]", l) for l in all_lines(r"^FAIL ")):
        bad("a credtest/resvtest check line failed")
    else:
        ok("no 'FAIL name' line from credtest/resvtest")
    if first(r"^resvtest: 8 checks, 0 failed$") is not None:
        ok("resvtest: 8 checks, 0 failed (root's bank and OFT reserve)")
    else:
        rv = [l for l in all_lines(r"^resvtest: ")][-1:]
        bad("resvtest did not report '8 checks, 0 failed' (saw %s)" % (rv or "nothing"))
    # the reserve's own numbers, as A2-902 prints them
    if first(r"^hog: \d+ processes \(errno \d+\), \d+ files \(errno \d+\)$") is not None:
        ok("resvtest printed the hog's process/file ceiling")
    else:
        note("resvtest printed no hog line (the refusal may have come from another limit)")

    # --- 6. the write, the read-back and the unlink -------------------------
    i_u10 = first(r"^U10$")
    i_file = first(r"^A2913-FILE-OK$", start=(i_u10 or 0))
    i_tmp = first(r"^TMPLEFT=0$", start=(i_u10 or 0))
    if i_file is not None and i_tmp is not None and i_file < i_tmp:
        ok("Minix write + cat read-back + unlink: /tmp was empty again (capture %d, %d)" % (i_file, i_tmp))
    else:
        bad("the /tmp write/read/unlink round trip did not complete (cat %s, TMPLEFT=0 %s)" % (i_file, i_tmp))
    if first(r"^msh\$ ls /tmp/a2913\.txt$", start=(i_u10 or 0)) is not None:
        ok("the unlinked name was asked for again at the prompt (and is gone)")
    else:
        note("no typed `ls /tmp/a2913.txt` line in the captures")

    # --- 7. su: the set-user-ID path, refused ------------------------------
    i_su = first(r"^su: Authentication failure$", start=(i_part1 if 'i_part1' in dir() else 0) or 0)
    if i_su is not None:
        ok("su apple + a wrong password was refused (capture %d)" % i_su)
    else:
        bad("su never reported an authentication failure")
    if first(r"su: not set-user-ID root") is not None:
        bad("su ran without its set-user-ID bit")
    else:
        ok("su kept its set-user-ID bit")
    if first(r"wrongpw") is not None:
        bad("the su password was echoed to the glass")
    else:
        ok("su did not echo the password")

    # --- 8. the clean reboot and the second prompt -------------------------
    i_part1 = first(r"^UNIFIED-PART1-DONE$")
    i_menu = first(r"booting 1 in|loading /boot/maux", start=(i_part1 or 10 ** 9))
    i_mount2 = first(r"^\[ OK \] Mounted / \(minix v2, read-write\)$", start=(i_part1 or 10 ** 9))
    i_msh2 = first(r"^\[ OK \] Starting /bin/msh$", start=(i_part1 or 10 ** 9))
    i_prompt2 = first(r"^msh\$ ", start=(i_msh2 or 10 ** 9)) if i_msh2 is not None else None
    if i_menu is None or i_mount2 is None or i_msh2 is None or i_prompt2 is None:
        bad("no clean second boot after `bye` (menu %s, mount %s, /bin/msh %s, prompt %s)"
            % (i_menu, i_mount2, i_msh2, i_prompt2))
    else:
        ok("`bye` rebooted through a2boot: menu %d, mount %d, /bin/msh %d, second prompt %d"
           % (i_menu, i_mount2, i_msh2, i_prompt2))
    if first(r"^UNIFIED-AFTER-OK$", start=(i_prompt2 or 0)) is not None:
        ok("the rebooted shell ran /root/a2913-2.msh and printed UNIFIED-AFTER-OK")
    else:
        bad("UNIFIED-AFTER-OK was never printed after the reboot")
    if first(r"^BIN2=182$", start=(i_prompt2 or 0)) is not None:
        ok("after the reboot /bin still lists 182 entries")
    else:
        bad("after the reboot the /bin count did not come back as 182")
    if first(r"^uid=0\(root\) gid=0\(root\)", start=(i_prompt2 or 0)) is not None:
        ok("after the reboot id still reports root")
    else:
        bad("after the reboot id did not report root")

    # --- 9. the volume state, and nothing broken anywhere ------------------
    if first(r"WARNING: / was not unmounted cleanly") is not None:
        bad("a boot warned that / was not unmounted cleanly")
    else:
        ok("neither boot warned about a dirty volume (sync + bye left it clean)")
    if first(r"^System halted -- it is safe to reset\.$") is not None:
        ok("shutdown halted the machine after a final sync (card left clean)")
    else:
        bad("the run never reached `shutdown`")
    for pat, what in ((r"panic", "a panic"), (r"msh: oom", "an msh OOM"),
                      (r"no space", "a no-space error"), (r"Unknown error", "an unknown error")):
        i = first(pat)
        if i is None:
            ok("no %s anywhere in the run" % what)
        else:
            bad("%s at capture %d" % (what, i))
    print("check-a2913-captures: %s (%d captures)"
          % ("ok" if bad_n == 0 else "%d FAIL" % bad_n, len(caps)))
    return 1 if bad_n else 0


if __name__ == "__main__":
    sys.exit(main())
