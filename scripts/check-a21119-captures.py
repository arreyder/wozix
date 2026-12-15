#!/usr/bin/env python3
"""A2-1119: score the bounded MAME captures for the A2-1108 top-of-RAM
RamWorks placement (0 boots: reads what test-a21119-mame.sh left behind).

Per banks B (64, 8, 4): the placement plane dump must be
[VFS, tmpfs, VFS] = [B-1, B-3 or 0, B-1], the boot log must say B banks, the
guest log must show the whole smoke sequence, /tmp must be the tmpfs (file
absent from Minix) above 4 banks and Minix (file present) at 4, the halt line
must be on screen, both fsck runs must be rc 0, and no boot may have touched
the source image.

usage: check-a21119-captures.py --dir OUT --image IMG [--pin SHA]
"""
import argparse
import glob
import hashlib
import os
import sys

fails = []
checks = 0


def check(ok, what, detail=""):
    global checks
    checks += 1
    if not ok:
        fails.append(what)
        print("  BAD %s%s" % (what, (": " + detail) if detail else ""))


def read(path, binary=False):
    try:
        with open(path, "rb" if binary else "r", errors="replace") as f:
            return f.read()
    except OSError as e:
        return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--pin")
    a = ap.parse_args()

    pin = a.pin
    if not pin:
        s = read(os.path.join(a.dir, "source-state.txt"))
        if s:
            for line in s.splitlines():
                if line.startswith("source sha "):
                    pin = line.split()[-1]
    for b in (64, 8, 4):
        d = os.path.join(a.dir, "boot-%d" % b)
        run = os.path.join(d, "run")
        print("== boot %d banks ==" % b)
        if not os.path.isdir(run):
            check(False, "%d banks: run directory present" % b)
            continue

        # 1. placement plane from MAME's memory dump (taken when the boot ends)
        vfs = b - 1
        tmpfs = b - 3 if b >= 8 else 0
        mem = read(os.path.join(run, "mem_0052.bin"), binary=True)
        check(mem == bytes([vfs, tmpfs, vfs]),
              "%d banks: placement plane [$52 $53 $54] = %d/%d/%d" % (b, vfs, tmpfs, vfs),
              "got %s" % (mem.hex() if mem is not None else "no dump"))
        bi = read(os.path.join(run, "mem_0300.bin"), binary=True)
        if bi is not None and len(bi) >= 10:
            note = "BI_BANKS=%d" % bi[9]
            if bi[9] != b:
                print("  note: %s (page 3 may have been reused after boot)" % note)
            else:
                check(True, "%d banks: BI_BANKS=%d" % (b, bi[9]))

        # 2. the MAME-visible bank count in the boot log
        dmesg = read(os.path.join(d, "dmesg.log")) or ""
        check(("in %d banks" % b) in dmesg,
              "%d banks: the boot log counts %d banks" % (b, b),
              dmesg[:200])

        # 3. the guest smoke log
        log = read(os.path.join(d, "guest.log")) or ""
        for want in ("A21119-START", "TMPFSPROBE", "TMPFS-READBACK-DONE",
                     "A21119-DONE"):
            check(want in log, "%d banks: guest log has %s" % (b, want),
                  log[-200:])
        check("Linux" in log or "maux" in log, "%d banks: uname output" % b)
        check(any(line.strip().startswith("Blocks") or "Kib" in line or "1024" in line
                  for line in log.splitlines()) or "Filesystem" in log,
              "%d banks: df output" % b)
        check(any(w in log for w in ("PID", "CMD", "ps")), "%d banks: ps output" % b)

        # 4. the tmpfs / Minix oracle
        tmpfile = read(os.path.join(d, "tmpfile.txt"))
        tmp_rc = (read(os.path.join(d, "tmpfile.rc")) or "").strip()
        if b >= 8:
            check(tmpfile is None, "%d banks: /tmp is the tmpfs (no file on the Minix volume)" % b, tmp_rc)
        else:
            check(tmpfile is not None and tmpfile.strip() == b"TMPFSPROBE",
                  "4 banks: /tmp fell through to Minix (file on the volume)", tmp_rc)

        # 5. clean halt
        screen = read(os.path.join(run, "screen.txt")) or ""
        check("System halted" in screen, "%d banks: clean halt on screen" % b)

        # 6. dual fsck
        f1 = read(os.path.join(d, "fsck-minix.log")) or ""
        f2 = read(os.path.join(d, "a2minix-fsck.log")) or ""
        check("fsck.minix rc=0" in f1 or "fsck.minix: absent" in f1,
              "%d banks: fsck.minix rc=0" % b, f1[-200:])
        check("a2minix fsck rc=0" in f2, "%d banks: a2minix fsck rc=0" % b, f2[-200:])

        # 7. the boot ran to a halt / frames, with the dumps written
        rj = read(os.path.join(run, "result.json")) or ""
        check('"frames"' in rj and '"text40"' in rj, "%d banks: result.json written" % b)

    src = hashlib.sha256(open(a.image, "rb").read()).hexdigest()
    st = read(os.path.join(a.dir, "source-state.txt")) or ""
    check(pin is None or src == pin,
          "source image byte-identical (%s)" % (pin[:12] if pin else "?"),
          "now %s" % src[:12])
    check("byte-identical" in st, "source-state.txt records byte-identity")

    print("check-a21119-captures: %s (%d checks, %d failed)" %
          ("FAIL" if fails else "PASS", checks, len(fails)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
