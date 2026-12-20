#!/usr/bin/env python3
"""A2-580 unit test for scripts/check-vfs-e2e-result.py.

Runs the checker against synthetic result.json + screen.txt + a real (tiny)
Minix image built with `a2minix mkfs`, and against failure variants. No MAME.

  python3 scripts/test_check_vfs_e2e_result.py [--a2minix PATH]
"""
import argparse
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

NAMES_LEN = 13


def load_checker():
    spec = importlib.util.spec_from_file_location(
        "check_vfs_e2e_result", os.path.join(HERE, "check-vfs-e2e-result.py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


def good_mailbox(chk=None):
    """A $0300-page mailbox image with every check passing."""
    mb = bytearray(0x80)
    mb[0x00:0x04] = b"A2LB"
    mb[0x04] = 2                     # done
    mb[0x05] = 0                     # no failures
    mb[0x10] = 2                     # unit
    mb[0x11] = 7                     # slot
    mb[0x13] = 4                     # devices
    mb[0x14:0x17] = bytes([0xFF, 0xFF, 0x00])   # 65535 blocks
    mb[0x17] = 0x00                  # mount error
    mb[0x18:0x1A] = (17).to_bytes(2, "little")
    mb[0x1A:0x1C] = (0x1234).to_bytes(2, "little")
    mb[0x1C:0x1E] = (256).to_bytes(2, "little")
    mb[0x1E:0x20] = (32).to_bytes(2, "little")
    for i in range(NAMES_LEN):
        mb[0x20 + i] = 0
    mb[0x3F] = NAMES_LEN
    # $0340+k are the k'th OP's error byte; every op succeeds in the passing
    # run (the $46/$47/$53 results are check verdicts, not op slots)
    for i in range(13):
        mb[0x40 + i] = 0x00
    mb[0x7C] = 13
    if chk:
        mb[chk] = 1
    return bytes(mb).hex()


def write_run(d, mailbox, complete=True):
    os.makedirs(d, exist_ok=True)
    json.dump({"mailbox": mailbox, "text40": ["A2-580 FULL VFS E2E", "DONE. CHECKS=0D FAILS=00"],
               "complete": complete, "frames": 2400, "emu_time": 40.0,
               "marks": [[1, 1.0], [13, 2.0]], "cpu_clock": 1021800},
              open(os.path.join(d, "result.json"), "w"))
    open(os.path.join(d, "screen.txt"), "w").write("A2-580 FULL VFS E2E\n")


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--a2minix", default=os.path.join(ROOT, "build/m7e2e/a2minix"))
    a = ap.parse_args(argv)

    a2minix = a.a2minix
    if not os.path.exists(a2minix):
        # build it on demand
        os.makedirs(os.path.join(ROOT, "build/m7e2e"), exist_ok=True)
        env = dict(os.environ, GOFLAGS="-buildvcs=false")
        subprocess.run(["go", "build", "-o", a2minix, "./cmd/a2minix"],
                       cwd=ROOT, check=True, env=env)
    checker = os.path.join(HERE, "check-vfs-e2e-result.py")
    work = tempfile.mkdtemp(prefix="a2-580-check.")
    checks = 0
    fails = 0

    def run(name, mailbox, want_rc, minix=None, complete=True):
        nonlocal checks, fails
        checks += 1
        d = os.path.join(work, name)
        write_run(d, mailbox, complete)
        img = minix or good_image()
        p = subprocess.run([sys.executable, checker, "--run", d, "--minix", img,
                            "--a2minix", a2minix, "--out", os.path.join(d, "verdict.txt")],
                           capture_output=True, text=True)
        ok = (p.returncode == 0) == (want_rc == 0)
        if not ok:
            fails += 1
        print(f"{'ok  ' if ok else 'FAIL'} {name}: rc={p.returncode} want={want_rc}")
        if not ok:
            print("    " + (p.stdout + p.stderr).replace("\n", "\n    ")[:800])
        return p.stdout

    def good_image():
        img = os.path.join(work, "good.minix")
        if not os.path.exists(img):
            subprocess.run([a2minix, "mkfs", "-2", "-n", "30", "-i", "32", "-z", "64", img],
                           check=True, capture_output=True)
        return img

    def bad_image():
        img = os.path.join(work, "bad.minix")
        with open(img, "wb") as f:
            f.write(b"\x00" * 4096)
        return img

    out = run("all-pass", good_mailbox(), 0)
    assert "VERDICT: PASS" in out, "the all-pass run must say PASS"

    run("check-6-fail", good_mailbox(0x20 + 6), 1)
    run("check-12-fail", good_mailbox(0x20 + 12), 1)

    mb = bytearray(bytes.fromhex(good_mailbox()))
    mb[0x04] = 1                       # still running
    run("state-1", bytes(mb).hex(), 1)

    mb = bytearray(bytes.fromhex(good_mailbox()))
    mb[0x3F] = 5                       # too few checks
    run("nchk-short", bytes(mb).hex(), 1)

    mb = bytearray(bytes.fromhex(good_mailbox()))
    mb[0x00:0x04] = b"XXXX"
    run("bad-magic", bytes(mb).hex(), 1)

    # op slots are labelled by OPERATION, not by check name (A2-582 finding 3)
    mb = bytearray(bytes.fromhex(good_mailbox()))
    mb[0x40 + 6] = 0xFF                # op slot 6 = OPEN new file (rw)
    out = run("op-not-run-slot6", bytes(mb).hex(), 1)
    assert "op slot 6 (OPEN new file (rw)) never ran" in out, \
        "op slot 6 must be labelled by its operation"
    assert "VFS CREATE+WRITE+READBACK" not in out.split("per-op")[1], \
        "op slots must not be labelled with check names"

    mb = bytearray(bytes.fromhex(good_mailbox()))
    mb[0x40 + 12] = 0xFF               # op slot 12 = SYNC
    out = run("op-not-run-slot12", bytes(mb).hex(), 1)
    assert "op slot 12 (SYNC) never ran" in out, "op slot 12 must be labelled SYNC"

    # the report lists every op slot with its operation name
    out = run("op-labels", good_mailbox(), 0)
    for i, name in enumerate(["MOUNT rw", "OPEN / (readdir)", "READ / (readdir)",
                              "OPEN known file", "READ known file", "CREATE new file",
                              "OPEN new file (rw)", "WRITE new file", "OPEN new file (read)",
                              "READ new file", "MKDIR", "UNLINK", "SYNC"]):
        assert f"op {i:2d} $" in out and name in out, f"missing op slot {i} ({name})"

    run("no-mailbox", "", 1)
    run("bad-fsck", good_mailbox(), 1, minix=bad_image())

    # the loader's own failure counter must fail the run too
    mb = bytearray(bytes.fromhex(good_mailbox()))
    mb[0x05] = 1
    run("loader-fails", bytes(mb).hex(), 1)

    shutil.rmtree(work, ignore_errors=True)
    print(f"checks={checks} fails={fails}")
    print("test_check_vfs_e2e_result: " + ("PASS" if fails == 0 else "FAIL"))
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
