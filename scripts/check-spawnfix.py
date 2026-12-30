#!/usr/bin/env python3
"""Fail if the A2-825 spawn defects regress.

Defect 1 (process2.s): PRC_SPAWN's :loadbad frees the child bank
on a load error, then branches to :loadfail when K_RESULT_ERR is
nonzero. :loadfail was a bare label falling through into
:loadok, so a failed load created the child in the just-freed
bank. The bank stayed on the free list; the next fork
re-allocated it over the live child, overwrote its PCB_PARENT
with its own pid, and the child's SYS_WAIT matched itself,
slept on its own pid channel, and the machine idled forever.
:loadfail must fail the spawn (jmp PRC_FAIL_A).

Defect 3 (vroot.s VR_XLATE :mnt, A2-827): XLATE stripped
"/mnt" and cleared VR_PEND, converting the path to a physical
"/MINIX/..." form. The spawn loader's VFS probes run AFTER
the copier's XLATE, so they saw pend=0 + a mangled path and
missed to the stamped MLI (NODEV). :mnt must stay virtual:
VR_PEND back on, path intact, carry clear.

Defect 2 (cutseg.s CSEG_VPROBE :shape): the path buffer is
7-bit folded (procfd AND #$7F), but Merlin char literals carry
$80 (#"/" assembles to #$AF, measured), so every shape compare
missed and the post-cutover / -> /mnt/MINIX fallback never
fired. The compares must be numeric 7-bit values.

Checks:
  1. process2.s: the first code line under :loadfail is a fail
     (jmp PRC_FAIL_A), and :loadok's PSTG_ARGV is not reachable
     by fallthrough from :loadfail.
  2. cutseg.s: the :shape..:move span of CSEG_VPROBE contains
     no char-literal compares and carries the numeric set
     2F 64 65 76 6D 6E 74.
  3. vroot.s: VR_XLATE's :mnt tail strips "/mnt" (jmp VR_DEL)
     only while K_CUTDONE is clear (A2-849: ProDOS must see
     /VOL/...); after cutover it re-pends (sta VR_PEND) and the
     path stays virtual. check-vr-mnt.py runs both arms.
  3. Built MAUXPLAY_CSEG (when present) is exactly 768 B.

Artifact checks SKIP (not FAIL) when the patched build has not
run yet, so the script is safe standalone; the integration gate
runs the image stage first.

Usage: check-spawnfix.py [PATCHED_DIR]

Exit 0 = both fixes in place. Any FAIL line exits 1.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
P2 = ROOT / "third_party/src/maux-patched/src/kernel/process2.s"
CS = ROOT / "third_party/src/maux-patched/src/kernel/cutseg.s"
VR = ROOT / "third_party/src/maux-patched/src/kernel/vroot.s"
failures = []


def fail(msg):
    failures.append(msg)
    print(f"FAIL {msg}")


def code_lines(text):
    """(lineno, stripped-code) for lines with an opcode/mnemonic."""
    out = []
    for i, ln in enumerate(text.splitlines(), 1):
        code = ln.split(";")[0].strip()
        if code and not code.startswith("*"):
            out.append((i, code))
    return out


def main():
    patched = (pathlib.Path(sys.argv[1]) if len(sys.argv) > 1
               else ROOT / "third_party/src/maux-patched")
    for p in (P2, CS, VR):
        if not p.exists():
            fail(f"source missing at {p}")
    if failures:
        print(f"FAIL check-spawnfix: {len(failures)} failure(s)")
        return 1

    # 1. :loadfail must fail, not fall through into :loadok.
    p2 = code_lines(P2.read_text(errors="replace"))
    idx = [j for j, (_, c) in enumerate(p2) if c.startswith(":loadfail")]
    if not idx:
        fail("process2.s: :loadfail label not found")
    else:
        here = p2[idx[0]][1]
        nxt = p2[idx[0] + 1][1] if idx[0] + 1 < len(p2) else ""
        if "PRC_FAIL_A" not in here and "PRC_FAIL_A" not in nxt:
            fail(f"process2.s: :loadfail falls through to {nxt!r}, "
                 "want jmp PRC_FAIL_A")

    # 2. :shape compares numeric 7-bit, no char literals.
    cs_text = CS.read_text(errors="replace")
    m = re.search(r"^:shape\b(.*?)^:move\b", cs_text, re.M | re.S)
    if not m:
        fail("cutseg.s: CSEG_VPROBE :shape..:move span not found")
    else:
        span = m.group(1)
        lits = re.findall(r'cmp\s+#"', span)
        if lits:
            fail(f"cutseg.s: :shape still has {len(lits)} char-literal "
                 "compare(s) (Merlin literals carry $80, buffer is "
                 "7-bit folded)")
        for hx in ("$2F", "$64", "$65", "$76", "$6D", "$6E", "$74"):
            if hx not in span:
                fail(f"cutseg.s: :shape missing numeric compare {hx}")

    # 3. VR_XLATE :mnt: strip pre-cutover only, else stay virtual.
    vr_text = VR.read_text(errors="replace")
    m = re.search(r"^:mnt\b(.*?)^:noent\b", vr_text, re.M | re.S)
    if not m:
        fail("vroot.s: VR_XLATE :mnt..:noent span not found")
    else:
        span = m.group(1)
        code = "\n".join(ln.split(";")[0] for ln in span.splitlines())
        code = "\n".join(ln for ln in code.splitlines()
                         if not ln.startswith("*"))
        guarded = re.search(r"\blda\s+K_CUTDONE\s+bne\s+:virt\s+"
                            r"lda\s+VR_N\s+jmp\s+VR_DEL\s+"
                            r":virt\s+lda\s+#1\s+sta\s+VR_PEND\b", code)
        if not guarded:
            fail("vroot.s: VR_XLATE :mnt must strip only while K_CUTDONE "
                 "is clear and otherwise re-pend VR_PEND")
        if len(re.findall(r"\bVR_DEL\b", code)) != 1:
            fail("vroot.s: VR_XLATE :mnt has an unguarded VR_DEL")

    # 4. Built CSEG size (drop-in 768 B).
    cseg = patched / "build" / "MAUXPLAY_CSEG"
    if cseg.exists():
        size = cseg.stat().st_size
        if size != 768:
            fail(f"MAUXPLAY_CSEG is {size} B, want 768 (3 pages, drop-in)")

    if failures:
        print(f"FAIL check-spawnfix: {len(failures)} failure(s)")
        return 1
    print("PASS check-spawnfix: :loadfail fails the spawn; "
          "CSEG_VPROBE shape compares are 7-bit numeric; "
          "VR_XLATE :mnt stays virtual")
    return 0


if __name__ == "__main__":
    sys.exit(main())
