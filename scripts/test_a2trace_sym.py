#!/usr/bin/env python3
"""test_a2trace_sym.py -- A2-1068 host self-test for tools/a2trace-sym.py (0 boots).

Builds two synthetic worktrees: one with the direct kernel's exact LC labels
(build/direct/obj/copyin.lbl + bulkio.lbl) and one without.  The Merlin32
listing in both names $E000-$E2FF after the non-resident cutseg.s segment
(_shape at $E1B2, CSEG_QNEXT at $E032, a NEAR_E000 label at $DFFE).  With the
exact labels, $E000-$E1FF must resolve to copyin.s/bulkio.s and the stale
labels (including the $DFFE spillover) must not appear; without them the old
kern/cseg fallback must still work.

The tool is a local lab tool (outside the repo).  Resolution order:
  $A2TRACE_SYM, a2trace-sym on PATH, ~/wozix/tools/
  a2trace-sym.py.  If none exists the test prints SKIP and exits 0.

usage: test_a2trace_sym.py [--quiet]
exit:  0 = every case behaved (or the tool is absent); 1 = a case did not
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

LISTING = "\n".join([
    "  100 | 84        ../kernel/procfd.s      1 | Code        | 11 |         |    1 | 00/DF00 : EA          | NEAR_E000       nop",
    "  101 | 84        ../kernel/cutseg.s      1 | Code        | 11 |         |    1 | 00/DFFE : EA          | NEAR_E000_X     nop",
    "32640 | 84        ../kernel/cutseg.s     99 | Code        | 11 |         |    1 | 00/E032 : CA          | CSEG_QNEXT      dex",
    "32963 | 84        ../kernel/cutseg.s    422 | Empty       | 11 |         |    0 | 00/E1B2               | _shape",
    "32966 | 84        ../kernel/cutseg.s    425 | Code        | 11 |         |    3 | 00/E1AF : AE 70 2E    | STALE_TAIL      ldx   PRC_PATH_DST",
    "",
])

COPYIN = "al 00E000 .copyin_lc\nal 00E040 .@long\n"
BULKIO = ("al 00E100 .bulk_irq_entry\nal 00E190 .copy\n"
          "al 00E1FD .pages\nal 00E1FE .first\n")


def find_tool():
    if os.environ.get("A2TRACE_SYM"):
        return os.environ["A2TRACE_SYM"]
    on_path = shutil.which("a2trace-sym")
    if on_path:
        return on_path
    local = "~/wozix/tools/a2trace-sym.py"
    return local if os.path.exists(local) else None


def make_tree(root, with_lc_labels):
    build = root / "third_party/src/maux-patched/build"
    build.mkdir(parents=True)
    (build / "MAUXPLAY.SYSTEM_Output.txt").write_text(LISTING)
    if with_lc_labels:
        obj = root / "build/direct/obj"
        obj.mkdir(parents=True)
        (obj / "copyin.lbl").write_text(COPYIN)
        (obj / "bulkio.lbl").write_text(BULKIO)


def resolve(tool, root, *addrs):
    r = subprocess.run([sys.executable, tool, "--root", str(root), *addrs],
                       capture_output=True, text=True)
    assert r.returncode == 0, "tool exited %d: %s" % (r.returncode, r.stderr)
    out = {}
    for line in r.stdout.splitlines():
        if line.startswith("$"):
            addr, _, rest = line.partition("  ")
            out[addr] = rest
    return out


def main():
    quiet = "--quiet" in sys.argv
    tool = find_tool()
    if not tool:
        print("SKIP: a2trace-sym not found (set A2TRACE_SYM)")
        return 0
    cases = bad = 0
    with tempfile.TemporaryDirectory() as tmp:
        direct = Path(tmp) / "direct"
        stale = Path(tmp) / "stale"
        make_tree(direct, True)
        make_tree(stale, False)

        d = resolve(tool, direct, "E1B2", "E000", "E1FE", "E600", "DF00", "DFFE")
        s = resolve(tool, stale, "E1B2")
        def check(ok, msg):
            nonlocal cases, bad
            cases += 1
            if not ok:
                bad += 1
                print("FAIL " + msg)
            elif not quiet:
                print("ok   " + msg)

        check("lc:copy+0x22" in d.get("$E1B2", ""),
              "direct $E1B2 -> lc:copy+0x22 (got %r)" % d.get("$E1B2"))
        check("_shape" not in d.get("$E1B2", "") and "kern:" not in d.get("$E1B2", ""),
              "direct $E1B2 has no stale cutseg label")
        check("lc:copyin_lc" in d.get("$E000", ""),
              "direct $E000 -> lc:copyin_lc (got %r)" % d.get("$E000"))
        check("lc:first" in d.get("$E1FE", ""),
              "direct $E1FE -> lc:first (got %r)" % d.get("$E1FE"))
        check("lc:" not in d.get("$E600", "") and "kern:" not in d.get("$E600", ""),
              "direct $E600 is past the claimed page (got %r)" % d.get("$E600"))
        check("kern:" in d.get("$DF00", "") and "NEAR_E000" in d.get("$DF00", ""),
              "direct $DF00 keeps the kernel listing (got %r)" % d.get("$DF00"))
        check("kern:" in d.get("$DFFE", "") and "lc:" not in d.get("$DFFE", ""),
              "direct $DFFE stays below the LC page (got %r)" % d.get("$DFFE"))
        check("kern:" in s.get("$E1B2", ""),
              "without exact labels $E1B2 still falls back to the listing (got %r)"
              % s.get("$E1B2"))

    print("test_a2trace_sym: %d ok / %d FAIL" % (cases - bad, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
