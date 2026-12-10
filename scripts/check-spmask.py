#!/usr/bin/env python3
"""Fail if the VRES SmartPort stub call runs with interrupts open (A2-817).

Post-cutover, an IRQ taken inside the SmartPort firmware's
inline-parameter dispatch returned through the kernel IRQ wrapper and
the firmware's stacked-frame adjust (+3) landed on a foreign frame,
corrupting its return into the VRES staging routine: mid-instruction
$1211 (php) overwrote the frame PCL slot and the staging rts popped a
stale PCH, trapping $AC32 BRK. Masking interrupts across the stub call
(SP_MASK_IRQ=1 in scripts/build-maux-vfs.sh) removes the race: the
firmware dispatch then always sees the pristine stub frame.

Checks:
  1. scripts/build-maux-vfs.sh assembles spblk/vfsp1_asm with
     SP_MASK_IRQ=1 and never SP_OPEN_IRQ=1.
  2. In build/maux-vfs/spblk.lst, sp_go's span from its php to the
     jsr stub contains sei (78) and no cli (58).
  3. In build/maux-vfs/vfsp1_asm.lst, up_sp_read/up_sp_write keep the
     tail-call form (jmp sp_read_blk512 / jmp sp_write_blk512) with no
     cli/sei bracket of their own.
  4. build/maux-vfs/VRES fits its fixed 768-byte window and the stub
     shape (jsr entry, cmd byte, plist word, rts) is intact at the
     labeled stub address.

Artifact checks SKIP (not FAIL) when build/maux-vfs has not been
built yet, so the script is safe to run standalone; the integration
gate runs the maux-image stage first. Partial artifacts FAIL.

Usage: check-spmask.py [BUILD_MAUX_VFS_DIR]

Exit 0 = masked stub call confirmed. Any FAIL line exits 1.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
failures = []


def fail(msg):
    failures.append(msg)
    print(f"FAIL {msg}")


def lst_span(path, label, end_re):
    """Listing lines from the first `label:` definition to the first end_re line.

    Definition lines carry the label after the address/byte columns;
    comment mentions (no bytes) are not definitions.
    """
    lines = path.read_text(errors="replace").splitlines()
    def_re = re.compile(
        rf"^[0-9A-Fa-f]{{6}}[rR]?\s+\d\s+(?:(?:[0-9A-Fa-f]{{2}}|rr)\s+){{0,3}}\s*{re.escape(label)}:"
        rf"|^{re.escape(label)}:")
    span, on = [], False
    for ln in lines:
        if not on and def_re.search(ln):
            on = True
        if on:
            span.append(ln)
            if re.search(end_re, ln):
                break
    return span


def first_opcodes(span):
    """First opcode byte of each listing line (format: AAAAAAr C BB ..)."""
    out = []
    for ln in span:
        m = re.match(r"^[0-9A-Fa-f]{6}[rR]?\s+\d\s+([0-9A-Fa-f]{2})\b", ln)
        if m:
            out.append(m.group(1).upper())
    return out


def main():
    build = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build" / "maux-vfs"
    have = {n: (build / n).exists()
            for n in ("spblk.lst", "vfsp1_asm.lst", "VRES", "vfsmaux.lbl")}
    any_art = any(have.values())
    all_art = all(have.values())
    if not any_art:
        print("SKIP artifact checks (build/maux-vfs not built)")

    # 1. Build flags (always checked: source is always present).
    script = (ROOT / "scripts" / "build-maux-vfs.sh").read_text()
    if "SP_MASK_IRQ=1" not in script:
        fail("build-maux-vfs.sh does not assemble with SP_MASK_IRQ=1")
    if "SP_OPEN_IRQ=1" in script:
        fail("build-maux-vfs.sh still assembles with SP_OPEN_IRQ=1")

    # 2. sp_go listing: php .. sei .. jsr stub, no cli in between.
    if have["spblk.lst"]:
        span = lst_span(build / "spblk.lst", "sp_go", r"\bjsr\b.*\bstub\b")
        if not span:
            fail("spblk.lst: sp_go label not found")
        else:
            ops = first_opcodes(span)
            if "08" not in ops:
                fail("spblk.lst: sp_go has no php before the stub call")
            if "78" not in ops:
                fail("spblk.lst: sp_go has no sei before the stub call")
            if "58" in ops:
                fail("spblk.lst: sp_go contains cli before the stub call")
    elif any_art:
        fail("spblk.lst missing but other build artifacts present")

    # 3. vfsp1 upcalls keep tail-call form.
    if have["vfsp1_asm.lst"]:
        for lbl, tgt in (("up_sp_read", "sp_read_blk512"),
                         ("up_sp_write", "sp_write_blk512")):
            span = lst_span(build / "vfsp1_asm.lst", lbl, rf"\bjmp\b.*{tgt}")
            text = "\n".join(span)
            if not span or tgt not in text:
                fail(f"vfsp1_asm.lst: {lbl} does not tail-jmp {tgt}")
            elif "58" in first_opcodes(span) or "78" in first_opcodes(span):
                # Opcode bytes only: inactive .else-branch lines are listed
                # without bytes and must not trip the check.
                fail(f"vfsp1_asm.lst: {lbl} grew a cli/sei bracket (VRES window)")
    elif any_art:
        fail("vfsp1_asm.lst missing but other build artifacts present")

    # 4. VRES binary: size + stub shape at labeled address.
    if have["VRES"] and have["vfsmaux.lbl"]:
        data = (build / "VRES").read_bytes()
        if len(data) != 768:
            fail(f"VRES size {len(data)} != 768 (fixed window $1000-$12FF)")
        lbl_text = (build / "vfsmaux.lbl").read_text()
        m = re.search(r"^al\s+([0-9A-F]{6})\s+\.stub\s*$", lbl_text, re.M)
        if not m:
            # stub is local; sp_entry = stub+1 (the jsr operand patched
            # by sp_find) is exported in the label file.
            m = re.search(r"^al\s+([0-9A-F]{6})\s+\.sp_entry\s*$", lbl_text, re.M)
        if m:
            stub_addr = int(m.group(1), 16)
            if "sp_entry" in m.group(0):
                stub_addr -= 1
            off = stub_addr - 0x1000
            shape = data[off:off + 7]
            if len(shape) < 7 or shape[0] != 0x20 or shape[3] > 3 or shape[6] != 0x60:
                fail(f"VRES stub shape broken at ${stub_addr:04X}: {shape.hex()}")
        else:
            print("SKIP stub shape (no .stub label in vfsmaux.lbl)")
    elif any_art:
        fail("VRES/vfsmaux.lbl pair incomplete in build dir")
    _ = all_art

    if failures:
        print(f"check-spmask: {len(failures)} FAIL(s)")
        return 1
    print("check-spmask: PASS (IRQ masked across SmartPort stub call)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
