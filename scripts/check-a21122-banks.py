#!/usr/bin/env python3
"""A2-1122: the tmpfs-disabled path must not crash, and the smallest card
that can run a shell must still run one.

The A2-1119 failure: with the tmpfs disabled, a2boot published $53 = 0 and
bulkio's `cpx $53` matched X = 0 (P1X_COPYIN), so a COPYIN upcall jumped
into bank 0 and the kernel died in an IRQ-entry storm.  A2-1122 publishes
$FF (A2K_TMPFS_NONE) instead.  This gate pins:

  * the static invariant: the disabled value is not a P1 vector index
    (0/2/4/6) and not a bank number, and stage 2 carries `ldx #$FF`;
  * sim --banks 4 (tmpfs off): the kernel SURVIVES -- the boot reaches the
    init retry loop ("init: shell failed, retrying") because one pool bank
    cannot hold both the idle process and the shell, but there is no crash
    and the placement plane is 3/$FF/3;
  * sim --banks 8: below the unified card's operational floor (A2-1612) --
    the card boots to msh but the smoke's second shell cannot start, so the
    script never runs and the card never halts;
  * sim --banks 10: the unified card's smallest working card (A2-1612; the
    console wrapper + getty + rc services moved A2-1122's 7-bank floor) --
    the full smoke runs and halts, and /tmp is the tmpfs, so the probe file
    is NOT on the Minix volume.

usage: check-a21122-banks.py SIM SPROM CARD WORKDIR ROOT
"""
import os
import re
import shutil
import subprocess
import sys

fails = []


def check(ok, what, detail=""):
    print("  %s %s" % ("ok " if ok else "BAD", what))
    if not ok:
        fails.append(what)
        if detail:
            print("      | " + detail[:400])


def norm(b):
    return bytes(c & 0x7F for c in b).replace(b"\r", b"\n").decode("latin1")


def stage(a2m, card, work, banks):
    scratch = os.path.join(work, "a21122-%d.hdv" % banks)
    boot = os.path.join(work, "a21122-%d.boot" % banks)
    shutil.copyfile(card, scratch)
    subprocess.run([a2m, "put", scratch, os.path.join(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__))), "scripts/a21119-smoke.msh"),
        "/root/a21119.msh", "--mode", "0755"], check=True, capture_output=True)
    with open(scratch, "rb") as f, open(boot, "wb") as g:
        g.write(f.read(512))
    return scratch, boot


def sim(sim_bin, sprom, scratch, boot, work, banks, extra):
    after = os.path.join(work, "a21122-%d-after.hdv" % banks)
    dump = os.path.join(work, "a21122-%d-main.bin" % banks)
    args = [sim_bin, boot, sprom, scratch, "--mockingboard", "--banks", str(banks),
            "--settle", "6000000", "--dump", dump, "--save", after, "--max",
            "600000000"]
    args += extra
    r = subprocess.run(args, capture_output=True, timeout=900)
    return r.stdout.decode("latin1"), after, dump


def main():
    if len(sys.argv) != 6:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    sim_bin, sprom, card, work, root = sys.argv[1:6]
    a2m = os.path.join(root, "build/tools/a2minix")

    # 1. static: the disabled value can never be a P1 vector index
    hdr = open(os.path.join(root, "os/maux/a2boot/a2boot.h"), errors="replace").read()
    m = re.search(r"#define\s+A2K_TMPFS_NONE\s+(\S+)", hdr)
    val = int(m.group(1), 0) if m else -1
    check(val > 0x7F and val not in (0, 2, 4, 6),
          "A2K_TMPFS_NONE=%s is not a P1 vector index" % hex(val))
    stage2 = open(os.path.join(root, "build/a2boot/stage2.bin"), "rb").read()
    check(bytes([0xA2, val]) in stage2,
          "stage 2 carries ldx #$%02X (the disabled sentinel)" % val)

    # 2. 4 banks: the crash is gone; the shell cannot start (bank budget)
    scratch, boot = stage(a2m, card, work, 4)
    out, after, dump = sim(sim_bin, sprom, scratch, boot, work, 4,
                           ["--on", "msh$", "msh /root/a21119.msh\r",
                            "--until", "init: shell failed, retrying"])
    check("init: shell failed, retrying" in out,
          "4 banks: the init retry loop runs (no crash)", out[-400:])
    d = open(dump, "rb").read() if os.path.exists(dump) else b""
    check(d[0x52:0x55] == bytes([3, val, 3]),
          "4 banks: placement plane is 3/$%02X/3" % val, d[0x52:0x55].hex())

    # 3. 8 banks: below the unified card's operational floor (A2-1612).
    #    The card boots to msh -- the wrapper, getty and the rc services
    #    fit -- but the smoke's second shell does not: the wrapper's
    #    execve of msh.real fails silently (its error goes to the
    #    orphaned PTY master), so the script never runs and the card
    #    never halts.  This pins the floor the 10-bank case measures
    #    from the other side.  Bounded max: the halt never comes.
    scratch, boot = stage(a2m, card, work, 8)
    out, after, dump = sim(sim_bin, sprom, scratch, boot, work, 8,
                           ["--on", "msh$", "msh /root/a21119.msh\r",
                            "--until", "System halted", "--max", "200000000"])
    check("msh$" in out and "System halted" not in out,
          "8 banks: below the floor, the smoke cannot run", out[-300:])
    r = subprocess.run([a2m, "cat", after, "/root/a21119.log"], capture_output=True)
    check(r.returncode != 0, "8 banks: the smoke log was never written")

    # 4. 10 banks: the unified card's smallest working card (A2-1612).
    #    A2-1122 pinned 7 banks for "the VFS + the idle process + a
    #    shell + a foreground program"; the console wrapper (A2-1516),
    #    getty and the rc services moved the floor to 10 banks (640
    #    KiB).  At 10 the full smoke runs and halts, and /tmp is the
    #    tmpfs (banks >= A2K_TMPFS_BANKS = 8), so the probe file is NOT
    #    on the Minix volume -- the tmpfs-off smoke of A2-1122 is no
    #    longer reachable on this card.
    scratch, boot = stage(a2m, card, work, 10)
    out, after, dump = sim(sim_bin, sprom, scratch, boot, work, 10,
                           ["--on", "msh$", "msh /root/a21119.msh\r",
                            "--until", "System halted"])
    check("System halted" in out, "10 banks: clean halt in the sim", out[-300:])
    r = subprocess.run([a2m, "cat", after, "/root/a21119.log"], capture_output=True)
    log = norm(r.stdout) if r.returncode == 0 else ""
    check("A21119-START" in log and "A21119-DONE" in log,
          "10 banks: the smoke script ran to its end", log[-300:])
    check("TMPFSPROBE" in log and "TMPFS-READBACK-DONE" in log,
          "10 banks: /tmp write+readback")
    check("BANK" in log and "msh" in log, "10 banks: ps with banks")
    r = subprocess.run([a2m, "cat", after, "/tmp/a21119-tmp"], capture_output=True)
    check(r.returncode != 0, "10 banks: /tmp is the tmpfs (no probe file on Minix)")

    print("check-a21122-banks: " + ("FAIL" if fails else "PASS"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
