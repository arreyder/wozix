#!/usr/bin/env python3
"""test_check_a2947_captures.py -- the A2-947 checker's host self-test.

Builds a synthetic run1 and run2 in a temp dir, checks that the real checker
passes them, then injects one fault at a time and checks that each is caught.
Costs 0 MAME boots, so a checker fix never needs one.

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

GUEST = {
    "run1": "A2947-1-START\nA2947-1-DONE\nSystem halted -- it is safe to reset.\n",
    "run2": "A2947-2-START\nA2947-XTERM-RC=0\nA2947-2-DONE\n"
            "System halted -- it is safe to reset.\n",
}
MARKS = {"run1": list(range(1, 11)), "run2": [1, 2]}
WINDOWS = {"run1": [0, 1, 2, 3, 4], "run2": [0]}   # a2prof numbers windows 0-based


def build(root, which):
    run = os.path.join(root, which)
    os.makedirs(os.path.join(run, "windows"), exist_ok=True)
    with open(os.path.join(run, "summary.txt"), "w") as fh:
        fh.write("frames=900 why=halt seen boots=1 card-sha %s\n" % SHA)
        fh.write("trace-bytes 12345 trace-lines 67\n")
    with open(os.path.join(run, "transcript.txt"), "w") as fh:
        fh.write(GUEST[which])
    with open(os.path.join(run, "postrun.txt"), "w") as fh:
        fh.write("fsck.minix rc 0\na2minix fsck rc 0\nblock0 identical\n"
                 "promoted image identical\n")
    with open(os.path.join(run, "trace"), "w") as fh:
        fh.write("@S lcbank2=0 lcram=0 ramrd=0 ramwrt=0 rwbank=0\n")
        for i, v in enumerate(MARKS[which]):
            fh.write("@W %d 37C %X\n" % (1000 + i * 500, v))
            fh.write("%d|AD|0|0|0|FF|30|0|0 9163: lda $9163\n" % (1001 + i * 500))
    ranked = {"run": which, "bound": {"aux.b04": "lsx", "aux.b03": "msh"},
              "windows": [{"kernel": k, "cycles": 1000 * (k + 1), "closed": True,
                           "top_flat": [{"name": "aux.b04:$0803", "cycles": 900}]}
                          for k in WINDOWS[which]]}
    with open(os.path.join(run, "windows", "ranked.json"), "w") as fh:
        json.dump(ranked, fh)
    if which == "run2":
        with open(os.path.join(run, "mock-x11.json"), "w") as fh:
            json.dump({"checks": {"typed_all": True, "output_seen": True}}, fh)
        open(os.path.join(run, "netgw.log"), "w").write("a2netgw listening on x\n")
        open(os.path.join(run, "tee.log"), "w").write("c2b 0000 0010\n")
    return run


def score(root, which):
    r = subprocess.run([sys.executable, "-I", "-B", CHECK, root, "--run", which,
                        "--expect-sha", SHA, "--quiet"],
                       capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def main():
    quiet = "--quiet" in sys.argv
    root = tempfile.mkdtemp(prefix="a2947-check-")
    cases = 0
    bad = 0
    try:
        for which in ("run1", "run2"):
            build(root, which)
            rc, out = score(root, which)
            cases += 1
            if rc != 0:
                bad += 1
                print("FAIL clean %s was rejected:\n%s" % (which, out))
            elif not quiet:
                print("ok   clean %s passes" % which)

            faults = [
                ("summary.txt", "boots=1", "boots=2", "a second boot"),
                ("summary.txt", SHA, "0" * 64, "a different card sha"),
                ("transcript.txt", "System halted", "System hang", "no halt banner"),
                ("postrun.txt", "fsck.minix rc 0", "fsck.minix rc 1", "a bad fsck"),
                ("postrun.txt", "promoted image identical", "promoted image CHANGED",
                 "a changed promoted image"),
                ("trace", "@W 1000 37C 1", "@W 1000 37C 9", "a wrong mark"),
            ]
            if which == "run1":
                faults.append(("transcript.txt", "A2947-1-DONE", "A2947-1-DONE-X",
                               "a missing end marker"))
            else:
                faults.append(("mock-x11.json", '"typed_all": true', '"typed_all": false',
                               "the mock failing to type"))
            for fname, old, new, what in faults:
                path = os.path.join(root, which, fname)
                orig = open(path).read()
                assert old in orig, (fname, old)
                open(path, "w").write(orig.replace(old, new, 1))
                rc, out = score(root, which)
                cases += 1
                if rc == 0:
                    bad += 1
                    print("FAIL %s: %s was not caught" % (which, what))
                elif not quiet:
                    print("ok   %s: %s is caught" % (which, what))
                open(path, "w").write(orig)

            # an unclosed window and a missing ranked report
            rj = os.path.join(root, which, "windows", "ranked.json")
            orig = open(rj).read()
            doc = json.loads(orig)
            doc["windows"][0]["closed"] = False
            open(rj, "w").write(json.dumps(doc))
            rc, _ = score(root, which)
            cases += 1
            if rc == 0:
                bad += 1
                print("FAIL %s: an unclosed window was not caught" % which)
            elif not quiet:
                print("ok   %s: an unclosed window is caught" % which)
            open(rj, "w").write(orig)
            os.remove(rj)
            rc, _ = score(root, which)
            cases += 1
            if rc == 0:
                bad += 1
                print("FAIL %s: a missing ranked.json was not caught" % which)
            elif not quiet:
                print("ok   %s: a missing ranked.json is caught" % which)
            open(rj, "w").write(orig)
    finally:
        shutil.rmtree(root, ignore_errors=True)
    print("test_check_a2947_captures: %s (%d cases)"
          % ("PASS" if bad == 0 else "FAIL", cases))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
