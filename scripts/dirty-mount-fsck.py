#!/usr/bin/env python3
"""P6.8 dirty-mount fsck policy -- host side of the /etc/rc boot hook.

usage: dirty-mount-fsck.py state  <image>   # print the Minix v2 s_state
       dirty-mount-fsck.py check  <image>   # quiet when clean, warn when dirty
       dirty-mount-fsck.py repair <image>   # preen (a2minix fsck -repair)

The guest hook in /etc/rc is driven by FSCK_ON_DIRTY / FSCK_AUTO_REPAIR in
/etc/rc.conf: a Minix v2 superblock (zone 1, offset 1024) whose s_state
(offset 1024 + 18, u16 little-endian) is MINIX_VALID_FS (1) was unmounted
cleanly; anything else (0, or a value a future fsck writes) is dirty and
needs a check.  The same bytes are what `fsck.minix` and `a2minix fsck`
validate, so the three oracles agree by construction.

Exit codes (the fsck convention the guest /bin/fsck uses):
  0 clean, 1 dirty found (or repaired), 2 not a Minix v2 image / I/O error,
  4 repair refused (unrepairable).  `repair` re-reads the image afterwards
and only returns 0 when the image is clean.
"""
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MINIX_VALID_FS = 0x0001
SB_OFF = 1024
STATE_OFF = SB_OFF + 18
MAGIC_OFF = SB_OFF + 16
MINIX_MAGIC = 0x2478


def a2minix_bin():
    env = os.environ.get("A2MINIX")
    if env:
        return env
    return os.path.join(ROOT, "build", "tools", "a2minix")


def read_state(image):
    """Return the u16 LE s_state, or raise ValueError when the image has no
    Minix v2 superblock (bad magic) or cannot be read."""
    with open(image, "rb") as f:
        head = f.read(SB_OFF + 20)
    if len(head) < SB_OFF + 20:
        raise ValueError("%s: too short to hold a Minix v2 superblock" % image)
    magic = struct.unpack_from("<H", head, MAGIC_OFF)[0]
    if magic != MINIX_MAGIC:
        raise ValueError("%s: not a Minix v2 image (magic 0x%04x)" % (image, magic))
    return struct.unpack_from("<H", head, STATE_OFF)[0]


def is_clean(state):
    return state == MINIX_VALID_FS


def describe(state):
    if is_clean(state):
        return "clean (s_state=1)"
    return "dirty (s_state=%d)" % state


def check(image, repair=False, out=sys.stdout, err=sys.stderr):
    """Apply the boot policy to one image.  Quiet when clean; a clear warning
    when dirty; a fail-closed preen when repair is asked for.  Returns an
    fsck-style exit code."""
    try:
        state = read_state(image)
    except (ValueError, OSError) as e:
        print("fsck: %s" % e, file=err)
        return 2
    if is_clean(state):
        return 0
    if not repair:
        print("WARNING: %s was not unmounted cleanly (%s); run fsck -p"
              % (image, describe(state)), file=out)
        return 1
    print("fsck: %s is %s; preening" % (image, describe(state)), file=out)
    r = subprocess.run([a2minix_bin(), "fsck", "-repair", image],
                       capture_output=True, text=True)
    if r.stdout:
        out.write(r.stdout)
    if r.returncode != 0:
        if r.stderr:
            err.write(r.stderr)
        print("fsck: %s: repair failed (rc=%d)" % (image, r.returncode), file=err)
        return 4
    try:
        after = read_state(image)
    except (ValueError, OSError) as e:
        print("fsck: %s" % e, file=err)
        return 2
    if not is_clean(after):
        print("fsck: %s: still %s after repair" % (image, describe(after)), file=err)
        return 4
    return 1  # repaired (the dirty finding was corrected)


def main(argv):
    if len(argv) != 3 or argv[1] not in ("state", "check", "repair"):
        print(__doc__.strip(), file=sys.stderr)
        return 2
    cmd, image = argv[1], argv[2]
    if cmd == "state":
        try:
            state = read_state(image)
        except (ValueError, OSError) as e:
            print("fsck: %s" % e, file=sys.stderr)
            return 2
        print(describe(state))
        return 0 if is_clean(state) else 1
    return check(image, repair=(cmd == "repair"))


if __name__ == "__main__":
    sys.exit(main(sys.argv))
