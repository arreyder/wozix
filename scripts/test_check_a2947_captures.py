#!/usr/bin/env python3
"""test_check_a2947_captures.py -- the A2-947/A2-953 checker's host self-test.

Builds a synthetic run1 and run2 in a temp dir, checks that the real checker
passes them, then injects one fault at a time and checks that each is caught.
Costs 0 MAME boots, so a checker fix never needs one.

A2-953 adds the a2953 variant: eight windows, the lsslot lines and the
w5100ctl no-hardware verdict.  Every string the checker expects there is
derived from the tool sources (apps/maux/lsslot.c, apps/maux/w5100ctl.c), so
this test also pins those expectations: a case per string that must be caught
when it is missing or wrong.

usage: test_check_a2947_captures.py [--quiet]
exit:  0 = every case behaved; 1 = a case did not
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CHECK = os.path.join(HERE, "check-a2947-captures.py")
SHA = "ab4f16062f5c4a66962c0efd2ec77d54d6dc9d90d9d157b7afaadd129279d23f"

# The lsslot block and the w5100ctl verdict as the real glass shows them
# (A2-913 recorded the same lsslot lines on this MAME profile; the w5100ctl
# line is apps/maux/w5100ctl.c's no-hardware path).
LSS = ("CPU      65C02 (required by this Wozix build)\n"
       "ROM      IIe enhanced ($FBB3=06 $FBC0=E0)\n"
       "banks    127 total, 36 free, 7 lazy (SYS_KSTAT)\n"
       "slot 1   none\nslot 2   Super Serial Card\n"
       "slot 3   internal 80-column ROM (not scanned)\n"
       "slot 4   none\nslot 5   none\nslot 6   none\nslot 7   SmartPort\n")

GUEST = {
    ("a2947", "run1"): "A2947-ALL-START\nA2947-VFS-DONE\nA2947-XTERM-RC=0\nA2947-ALL-DONE\n"
                       "System halted -- it is safe to reset.\n",
    ("a2953", "run1"): "A2953-ALL-START\nA2953-VFS-DONE\nA2953-XTERM-RC=0\n" + LSS +
                       "A2953-LSS-RC=0\nw5100ctl: device absent or readback failed\n"
                       "A2953-W5100-RC=1\nA2953-ALL-DONE\n"
                       "System halted -- it is safe to reset.\n",
}
MARKS = {("a2947", "run1"): list(range(1, 13)),
         ("a2953", "run1"): list(range(1, 17))}
WINDOWS = {("a2947", "run1"): [0, 1, 2, 3, 4, 5],   # a2prof numbers windows 0-based
           ("a2953", "run1"): [0, 1, 2, 3, 4, 5, 6, 7]}


def build(root, variant, which):
    key = (variant, which)
    run = os.path.join(root, which)
    os.makedirs(os.path.join(run, "windows"), exist_ok=True)
    with open(os.path.join(run, "summary.txt"), "w") as fh:
        fh.write("frames=900 why=halt seen boots=1 card-sha %s\n" % SHA)
        fh.write("trace-bytes 12345 trace-lines 67\n")
    with open(os.path.join(run, "transcript.txt"), "w") as fh:
        fh.write(GUEST[key])
    with open(os.path.join(run, "postrun.txt"), "w") as fh:
        fh.write("fsck.minix rc 0\na2minix fsck rc 0\nblock0 identical\n"
                 "promoted image identical\n")
    with open(os.path.join(run, "trace"), "w") as fh:
        fh.write("@S lcbank2=0 lcram=0 ramrd=0 ramwrt=0 rwbank=0\n")
        for i, v in enumerate(MARKS[key]):
            fh.write("@W %d 37C %X\n" % (1000 + i * 500, v))
            fh.write("%d|AD|0|0|0|FF|30|0|0 9163: lda $9163\n" % (1001 + i * 500))
    ranked = {"run": which, "variant": variant, "bound": {"aux.b04": "lsx", "aux.b03": "msh"},
              "windows": [{"kernel": k, "cycles": 1000 * (k + 1), "closed": True,
                           "top_flat": [{"name": "aux.b04:$0803", "cycles": 900}]}
                          for k in WINDOWS[key]]}
    with open(os.path.join(run, "windows", "ranked.json"), "w") as fh:
        json.dump(ranked, fh)
    with open(os.path.join(run, "mock-x11.json"), "w") as fh:
        json.dump({"checks": {"typed_all": True, "marker_output_seen": True},
                   "ok": True, "image_text8_total": 65}, fh)
    open(os.path.join(run, "netgw.log"), "w").write("a2netgw listening on x\n")
    open(os.path.join(run, "tee.log"), "w").write("c2b 0000 0010\n")
    return run


def score(root, variant, which):
    r = subprocess.run([sys.executable, "-I", "-B", CHECK, root, "--run", which,
                        "--variant", variant, "--expect-sha", SHA, "--quiet"],
                       capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def main():
    quiet = "--quiet" in sys.argv
    root = tempfile.mkdtemp(prefix="a2947-check-")
    cases = 0
    bad = 0

    def case(cond, what):
        nonlocal cases, bad
        cases += 1
        if not cond:
            bad += 1
            print("FAIL %s" % what)
        elif not quiet:
            print("ok   %s" % what)

    try:
        for variant, which in (("a2947", "run1"), ("a2953", "run1")):
            build(root, variant, which)
            rc, out = score(root, variant, which)
            case(rc == 0, "clean %s/%s passes%s" % (variant, which,
                                                    "" if rc == 0 else ":\n" + out))

            faults = [
                ("summary.txt", "boots=1", "boots=2", "a second boot"),
                ("summary.txt", SHA, "0" * 64, "a different card sha"),
                ("transcript.txt", "System halted", "System hang", "no halt banner"),
                ("postrun.txt", "fsck.minix rc 0", "fsck.minix rc 1", "a bad fsck"),
                ("postrun.txt", "promoted image identical", "promoted image CHANGED",
                 "a changed promoted image"),
                ("trace", "@W 1000 37C 1", "@W 1000 37C 9", "a wrong mark"),
                ("transcript.txt", "ALL-DONE", "ALL-DONE-X", "a missing end marker"),
                ("mock-x11.json", '"typed_all": true', '"typed_all": false',
                 "the mock failing to type"),
            ]
            if variant == "a2953":
                faults += [
                    ("transcript.txt", "A2953-LSS-RC=0", "A2953-LSS-RC=1",
                     "a failing lsslot"),
                    ("transcript.txt", "A2953-W5100-RC=1", "A2953-W5100-RC=0",
                     "a w5100ctl that claims success"),
                    ("transcript.txt", "w5100ctl: device absent or readback failed\n",
                     "w5100ctl: ok\n", "a missing w5100ctl verdict"),
                    ("transcript.txt", "CPU      65C02", "CPU      6502",
                     "an lsslot CPU line that is not 65C02"),
                    ("transcript.txt", "banks    127 total, 36 free, 7 lazy (SYS_KSTAT)",
                     "banks    unknown (SYS_KSTAT unavailable)",
                     "an lsslot bank census that did not run"),
                    ("transcript.txt", "slot 7   SmartPort\n", "",
                     "a missing lsslot slot line"),
                    ("transcript.txt", "A2953-W5100-RC=1\n",
                     "A2953-W5100-RC=1\nslot 3 ip 10.42.0.2 mask 255.255.255.0\n",
                     "a w5100ctl that invents a device"),
                ]
            for fname, old, new, what in faults:
                path = os.path.join(root, which, fname)
                orig = open(path).read()
                assert old in orig, (fname, old)
                open(path, "w").write(orig.replace(old, new, 1))
                rc, out = score(root, variant, which)
                case(rc != 0, "%s: %s is caught" % (variant, what))
                open(path, "w").write(orig)

            # an unclosed window and a missing ranked report
            rj = os.path.join(root, which, "windows", "ranked.json")
            orig = open(rj).read()
            doc = json.loads(orig)
            doc["windows"][0]["closed"] = False
            open(rj, "w").write(json.dumps(doc))
            rc, _ = score(root, variant, which)
            case(rc != 0, "%s: an unclosed window is caught" % variant)
            open(rj, "w").write(orig)
            os.remove(rj)
            rc, _ = score(root, variant, which)
            case(rc != 0, "%s: a missing ranked.json is caught" % variant)
            open(rj, "w").write(orig)

        # the transcript repeats every line once per capture: a check must
        # read a set, not demand a single occurrence (A2-953 boot 2 found the
        # w5100ctl rc line 17 times and the old check called it a failure)
        path = os.path.join(root, "run1", "transcript.txt")
        orig = open(path).read()
        open(path, "w").write(orig + orig + orig)
        rc, out = score(root, "a2953", "run1")
        case(rc == 0, "a transcript with every line repeated still passes%s"
             % ("" if rc == 0 else ":\n" + out))
        open(path, "w").write(orig.replace("A2953-W5100-RC=1", "A2953-W5100-RC=0", 1) + orig)
        rc, _ = score(root, "a2953", "run1")
        case(rc != 0, "one repeated line disagreeing is caught")
        open(path, "w").write(orig)

        # the variant is not optional: a2953's glass must not score as a2947
        rc, _ = score(root, "a2947", "run1")
        case(rc != 0, "the a2953 glass does not pass as a2947")
    finally:
        shutil.rmtree(root, ignore_errors=True)
    print("test_check_a2947_captures: %s (%d cases)"
          % ("PASS" if bad == 0 else "FAIL", cases))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
