#!/usr/bin/env python3
"""test-dirty-mount-fsck.py -- P6.8 host self-test for the boot dirty-mount hook.

Builds a temporary Minix v2 image with the Go host tool, then drives the same
policy the guest /etc/rc hook applies (scripts/dirty-mount-fsck.py):

  1. a freshly mkfs'd image is clean (s_state == MINIX_VALID_FS == 1) and the
     check passes quietly (exit 0, no output);
  2. flipping s_state to 0 -- and, separately, to a non-1 value -- is detected,
     warns clearly, and exits 1 without touching the image;
  3. `repair` preens with `a2minix fsck -repair` and leaves s_state == 1, after
     which BOTH oracles agree: `fsck.minix -f` and `a2minix fsck` exit 0;
  4. a non-Minix file is refused (exit 2), never rewritten;
  5. the staged guest hook and its /etc/rc.conf keys are present in the
     workstation image builder and the repo's etc/rc.conf.

usage: test-dirty-mount-fsck.py [--quiet]
exit:  0 = every case behaved; 1 = a case did not
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import importlib.util

spec = importlib.util.spec_from_file_location(
    "dirty_mount_fsck", os.path.join(ROOT, "scripts", "dirty-mount-fsck.py"))
dmf = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = dmf
spec.loader.exec_module(dmf)

A2M = dmf.a2minix_bin()
QUIET = "--quiet" in sys.argv[1:]
bad = 0
cases = 0


def check(cond, msg):
    global bad, cases
    cases += 1
    if not cond:
        bad += 1
        print("FAIL: " + msg)
    elif not QUIET:
        print("  ok: " + msg)


def run(*args):
    return subprocess.run(list(args), capture_output=True, text=True)


def build_a2minix():
    """Build build/tools/a2minix when a warm tree does not already have it."""
    if os.path.exists(A2M):
        return True
    env = dict(os.environ)
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", os.path.join(ROOT, "build", "gocache"))
    env.setdefault("GOPATH", os.path.join(ROOT, "build", "gopath"))
    os.makedirs(os.path.join(ROOT, "build", "tools"), exist_ok=True)
    r = subprocess.run(["go", "build", "-o", A2M, "./cmd/a2minix"],
                       cwd=ROOT, env=env, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stderr)
        return False
    return True


def flip_state(image, value):
    data = bytearray(open(image, "rb").read())
    struct.pack_into("<H", data, dmf.STATE_OFF, value)
    open(image, "wb").write(data)


def main():
    if not build_a2minix():
        print("test-dirty-mount-fsck: SKIP (cannot build a2minix)")
        return 0
    work = tempfile.mkdtemp(prefix="a2-dirty-fsck.")
    try:
        hello = os.path.join(work, "hello.txt")
        with open(hello, "w") as f:
            f.write("hello minix\n")
        clean = os.path.join(work, "clean.minix")
        for cmd in ([A2M, "mkfs", "-2", "-n", "30", "-i", "128", "-z", "1024", clean],
                    [A2M, "put", clean, hello, "/HELLO"],
                    [A2M, "mkdir", clean, "/SUB"],
                    [A2M, "put", clean, hello, "/SUB/NESTED"]):
            r = run(*cmd)
            if r.returncode != 0:
                print("setup failed:", cmd, r.stderr)
                return 1

        # 1. a clean volume: the hook is silent and exits 0
        check(dmf.read_state(clean) == 1, "a fresh mkfs image is s_state=1")
        import io
        out, err = io.StringIO(), io.StringIO()
        rc = dmf.check(clean, out=out, err=err)
        check(rc == 0 and out.getvalue() == "" and err.getvalue() == "",
              "clean volume: check is quiet and exits 0 (rc=%d out=%r)" % (rc, out.getvalue()))

        # 2. dirty: s_state 0, then a non-1 value
        for value in (0, 0x8000):
            dirty = os.path.join(work, "dirty-%d.minix" % value)
            shutil.copyfile(clean, dirty)
            flip_state(dirty, value)
            check(dmf.read_state(dirty) == value, "flipped s_state to %d" % value)
            out, err = io.StringIO(), io.StringIO()
            rc = dmf.check(dirty, out=out, err=err)
            check(rc == 1 and "not unmounted cleanly" in out.getvalue(),
                  "dirty s_state=%d: warns and exits 1 (rc=%d out=%r)"
                  % (value, rc, out.getvalue()))
            check(dmf.read_state(dirty) == value, "the read-only check did not rewrite the image")

        # 3. repair: preen leaves the volume clean and both oracles agree
        dirty = os.path.join(work, "repair.minix")
        shutil.copyfile(clean, dirty)
        flip_state(dirty, 0)
        out, err = io.StringIO(), io.StringIO()
        rc = dmf.check(dirty, repair=True, out=out, err=err)
        check(rc == 1, "repair reports the finding it corrected (rc=%d)" % rc)
        check(dmf.read_state(dirty) == 1, "after repair s_state is 1")
        r = run(A2M, "fsck", dirty)
        check(r.returncode == 0, "a2minix fsck exits 0 after repair (%s)"
              % (r.stdout + r.stderr).strip()[-70:])
        if shutil.which("fsck.minix"):
            r = run("fsck.minix", "-f", dirty)
            check(r.returncode == 0, "fsck.minix -f exits 0 after repair")
        else:
            print("  skip: fsck.minix not installed")

        # 4. a non-Minix file is refused, not rewritten
        junk = os.path.join(work, "junk.bin")
        with open(junk, "wb") as f:
            f.write(b"not a minix image" * 200)
        before = open(junk, "rb").read()
        out, err = io.StringIO(), io.StringIO()
        rc = dmf.check(junk, repair=True, out=out, err=err)
        check(rc == 2 and "not a Minix v2 image" in err.getvalue(),
              "a non-Minix file is refused (rc=%d err=%r)" % (rc, err.getvalue()))
        check(open(junk, "rb").read() == before, "the refused file was not rewritten")

        # 5. the staged guest hook and its keys are in the tree
        rc_conf = open(os.path.join(ROOT, "etc", "rc.conf")).read()
        for key in ("FSCK_ON_DIRTY=NO", "FSCK_AUTO_REPAIR=NO", "FSCK_IMAGE="):
            check(key in rc_conf, "etc/rc.conf carries %s" % key)
        builder = open(os.path.join(ROOT, "scripts",
                                    "build-direct-workstation-image.sh")).read()
        for needle in ("service fsck", "FSCK_ON_DIRTY=NO", "FSCK_IMAGE=/mnt/MINIX"):
            check(needle in builder, "the workstation builder carries %r" % needle)
        svc = open(os.path.join(ROOT, "apps", "maux", "service.c")).read()
        for needle in ("cmd_fsck", '\"-p\"', "fsck_auto_repair"):
            check(needle in svc, "service.c carries %r" % needle)
        rch = open(os.path.join(ROOT, "apps", "maux", "rc_conf.h")).read()
        for needle in ("FSCK_ON_DIRTY", "FSCK_AUTO_REPAIR", "FSCK_IMAGE",
                       "fsck_image"):
            check(needle in rch, "rc_conf.h carries %r" % needle)
    finally:
        shutil.rmtree(work, ignore_errors=True)

    print("test-dirty-mount-fsck: %d ok / %d FAIL" % (cases - bad, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
