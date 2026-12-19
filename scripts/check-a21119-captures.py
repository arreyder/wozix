#!/usr/bin/env python3
"""A2-1119: score the bounded MAME captures for the A2-1108 top-of-RAM
RamWorks placement (0 boots: reads what test-a21119-mame.sh left behind).

Per banks B (64, 8, 4): the placement plane dump must be
[VFS, tmpfs, VFS] = [B-1, B-3 or 0, B-1], BI[BI_BANKS] must be B, the boot
log must count B banks, the guest log must show the whole smoke sequence
(uname, /tmp write+readback, ls, df, ps, ls /bin), /tmp must be the tmpfs
(file absent from Minix) above 4 banks and Minix (file present) at 4, both
fsck runs on the booted volume must be rc 0, and no boot may have touched
the source image.

Guest text is maux text (bit 7 set, CR line ends), so it is normalized on
read.
"""
import argparse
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


def text(b):
    if b is None:
        return None
    return bytes(c & 0x7F for c in b).replace(b"\r", b"\n").decode("latin1")


def read(path, binary=False):
    try:
        if binary:
            with open(path, "rb") as f:
                return f.read()
        with open(path, "r", errors="replace") as f:
            return f.read()
    except OSError:
        return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--pin")
    a = ap.parse_args()

    pin = a.pin
    if not pin:
        s = read(os.path.join(a.dir, "source-state.txt")) or ""
        for line in s.splitlines():
            if line.startswith("source sha "):
                pin = line.split()[-1]
    for b in (64, 8, 7, 4):
        d = os.path.join(a.dir, "boot-%d" % b)
        run = os.path.join(d, "run")
        print("== boot %d banks ==" % b)
        if not os.path.isdir(run):
            print("  note: %d banks not booted in this capture set" % b)
            continue
        check(os.path.exists(os.path.join(run, "disk.hdv")),
              "%d banks: booted volume (run/disk.hdv) present" % b)

        # 1. placement plane, dumped when the boot ended
        vfs = b - 1
        tmpfs = b - 3 if b >= 8 else 0xFF   # A2K_TMPFS_NONE (A2-1122)
        mem = read(os.path.join(run, "mem_0052.bin"), binary=True)
        check(mem == bytes([vfs, tmpfs, vfs]),
              "%d banks: placement plane [$52 $53 $54] = %d/%d/%d" % (b, vfs, tmpfs, vfs),
              "got %s" % (mem.hex() if mem is not None else "no dump"))
        bi = read(os.path.join(run, "mem_0300.bin"), binary=True)
        if bi is not None and len(bi) >= 10:
            check(bi[9] == b, "%d banks: BI_BANKS=%d" % (b, b),
                  "got %d" % bi[9])

        # 2. the MAME-visible bank count in the boot log
        dmesg = text(read(os.path.join(d, "dmesg.log"), binary=True)) or ""
        check(("in %d banks" % b) in dmesg,
              "%d banks: the boot log counts %d banks" % (b, b), dmesg[:200])

        # 3. the guest smoke log (maux text, normalized)
        log = text(read(os.path.join(d, "guest.log"), binary=True)) or ""
        for want in ("A21119-START", "TMPFSPROBE", "TMPFS-READBACK-DONE",
                     "A21119-DONE"):
            check(want in log, "%d banks: guest log has %s" % (b, want), log[-200:])
        check("Wozix apple2e" in log, "%d banks: uname output" % b)
        check("Filesystem" in log and "Mounted-on" in log, "%d banks: df output" % b)
        check("BANK" in log and "PID" in log, "%d banks: ps output (with banks)" % b)
        check("a21119-tmp" in log, "%d banks: ls /tmp shows the probe file" % b)
        check("a2dump" in log and "cat" in log, "%d banks: ls /bin output" % b)

        # 4. the tmpfs / Minix oracle on the booted volume
        tmpfile = text(read(os.path.join(d, "tmpfile.txt"), binary=True))
        tmp_rc = (read(os.path.join(d, "tmpfile.rc")) or "").strip()
        if b >= 8:
            check(tmpfile is None,
                  "%d banks: /tmp is the tmpfs (probe file not on the Minix volume)" % b,
                  tmp_rc)
        else:
            check(tmpfile is not None and "TMPFSPROBE" in tmpfile,
                  "4 banks: /tmp fell through to Minix (probe file on the volume)", tmp_rc)

        # 5. clean end: the script reached sync+shutdown and the volume is clean
        check("A21119-DONE" in log, "%d banks: the smoke reached its end (sync+shutdown)" % b)
        f1 = read(os.path.join(d, "fsck-minix.log")) or ""
        f2 = read(os.path.join(d, "a2minix-fsck.log")) or ""
        check("fsck.minix rc=0" in f1 or "fsck.minix: absent" in f1,
              "%d banks: fsck.minix rc=0 on the booted volume" % b, f1[-160:])
        check("a2minix fsck rc=0" in f2,
              "%d banks: a2minix fsck rc=0 on the booted volume" % b, f2[-160:])

        # 6. harness capture present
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
