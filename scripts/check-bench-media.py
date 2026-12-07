#!/usr/bin/env python3
"""A2-389: pre-flash physical bench media verifier (HOST, dependency-free).

Guards M3/M4 physical flashing against:
  * stale/untracked release media (SHA-256 pin against benchmarks/results/integ/rc7/inputs.sha256 (or an explicit --inputs));
  * a destructive-tool leak (RAMTEST.SYS/.SYSTEM on a non-ramtest disk, A2-006 Finding 10);
  * an A2MON recovery disk built for the wrong SSC slot (must be SLOT 2, never SLOT 3);
  * missing/empty/stale Slot-2 firmware (`*-s2.bin`).

Uses only a raw ProDOS/directory substring scan, so it needs no `acx`.
Exit 0 = all selected gates pass; exit 1 = at least one gate failed closed.
"""
import argparse
import hashlib
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import machine_profile  # noqa: E402

STALE = "STALE/UNQUALIFIED MEDIA"
NMOS_S2 = "9476e52053de37ba186232b577022e803f457ec62eefa2002ccd3cfc20a0c151"
FW11 = [
    "a2mon-nmos-s2.bin", "a2mon-top-s2.bin", "a2mon-top-buffered-s2.bin",
    "a2mon-top-stream-s2.bin", "a2mon-top-baud-s2.bin", "a2mon-top-hs-s2.bin",
    "a2mon-ipv4-s2.bin", "a2mon-tcp-s2.bin", "a2mon-ssc-net-s2.bin",
    "a2mon-ssc-streams-s2.bin", "romcopy-stock-s2.bin",
]
DESTRUCTIVE = ("RAMTEST.SYS", "RAMTEST.SYSTEM")


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def load_inputs(path):
    """basename -> sha256 from an inputs.sha256 / SHA256SUMS file."""
    out = {}
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            parts = line.split()
            if len(parts) >= 2 and len(parts[0]) == 64:
                out[os.path.basename(parts[-1])] = parts[0].lower()
    return out


def _read(path):
    with open(path, "rb") as f:
        return f.read()


def check_release_image(path, expected_sha):
    """Gate 1: the file's SHA-256 must equal the frozen RC6 pin."""
    reasons = []
    if not os.path.isfile(path):
        return False, [f"{path}: missing"]
    if expected_sha is None:
        return False, [f"{path}: not pinned in inputs.sha256"]
    got = sha256_file(path)
    if got.lower() != expected_sha.lower():
        reasons.append(f"{STALE}: {os.path.basename(path)} sha256 {got} != pinned {expected_sha}")
    return (not reasons), reasons


def destructive_present(path):
    """Gate 2: is a RAMTEST.SYS/.SYSTEM file name on this disk image?"""
    data = _read(path)
    return any(tok.encode() in data for tok in DESTRUCTIVE)


def check_destructive(path, allow_ramtest=False):
    reasons = []
    if os.path.isfile(path) and not allow_ramtest and destructive_present(path):
        reasons.append(f"{path}: destructive RAMTEST.SYS/.SYSTEM present on a non-ramtest disk (A2-006 F10)")
    return (not reasons), reasons


def check_recovery(path):
    """Gate 3: a2mon.po must carry PRODOS + A2MON.SYSTEM with an SSC SLOT 2 banner."""
    reasons = []
    if not os.path.isfile(path):
        return False, [f"{path}: missing"]
    data = _read(path)
    for tokname in ("PRODOS", "A2MON.SYSTEM"):
        if tokname.encode() not in data:
            reasons.append(f"{path}: missing {tokname}")
    if b"SSC SLOT 2" not in data:
        reasons.append(f"{path}: no 'SSC SLOT 2' banner (recovery image is not Slot 2)")
    if b"SSC SLOT 3" in data:
        reasons.append(f"{path}: contains 'SSC SLOT 3' (wrong slot for this bench!)")
    return (not reasons), reasons


def fw_names(slot=2):
    return [re.sub(r"-s2\.bin$", f"-s{slot}.bin", n) for n in FW11]


def check_slot2_fw(fwdir, slot=2):
    """Gate 4: all 11 *-s<slot>.bin present, non-empty, and (slot 2) nmos pinned."""
    reasons = []
    for name in fw_names(slot):
        p = os.path.join(fwdir, name)
        if not os.path.isfile(p):
            reasons.append(f"{fwdir}: missing {name}")
        elif os.path.getsize(p) == 0:
            reasons.append(f"{fwdir}: empty {name}")
    nmos = os.path.join(fwdir, f"a2mon-nmos-s{slot}.bin")
    if slot == 2 and os.path.isfile(nmos) and sha256_file(nmos) != NMOS_S2:
        reasons.append(f"{nmos}: sha256 != {NMOS_S2}")
    return (not reasons), reasons


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--inputs", default="benchmarks/results/integ/rc7/inputs.sha256")
    ap.add_argument("--check-release", nargs="+", metavar="DISK",
                    help="release .po image(s); SHA-pinned + destructive-tool gate")
    ap.add_argument("--check-recovery", metavar="A2MON.PO", help="A2MON recovery disk")
    ap.add_argument("--check-slot2-fw", metavar="FWDIR", help="directory of *-s2.bin")
    ap.add_argument("--allow-ramtest", action="store_true")
    ap.add_argument("--machine-profile", metavar="PATH", help="machines/<profile>.json; infer SSC_SLOT")
    ap.add_argument("--ssc-slot", type=int, help="explicit SSC slot override")
    a = ap.parse_args(argv)

    slot = 2
    if a.machine_profile:
        try:
            slot = machine_profile.resolve_ssc_slot(a.machine_profile, a.ssc_slot)
        except machine_profile.ProfileError as e:
            print(f"check-bench-media: {e}", file=sys.stderr)
            return 2
    elif a.ssc_slot is not None:
        slot = a.ssc_slot

    if not (a.check_release or a.check_recovery or a.check_slot2_fw):
        print("check-bench-media: no --check-* gates requested", file=sys.stderr)
        return 2

    ok = True
    def report(label, good, reasons):
        nonlocal ok
        print(f"{'PASS' if good else 'FAIL'} {label}")
        for r in reasons:
            print(f"  - {r}")
        if not good:
            ok = False

    if a.check_release:
        pins = load_inputs(a.inputs) if os.path.isfile(a.inputs) else {}
        for disk in a.check_release:
            report(f"release {os.path.basename(disk)}",
                   *check_release_image(disk, pins.get(os.path.basename(disk))))
            report(f"destructive {os.path.basename(disk)}",
                   *check_destructive(disk, a.allow_ramtest))
    if a.check_recovery:
        report("recovery", *check_recovery(a.check_recovery))
        report(f"destructive {os.path.basename(a.check_recovery)}",
               *check_destructive(a.check_recovery, a.allow_ramtest))
    if a.check_slot2_fw:
        report(f"slot2-fw (slot {slot})", *check_slot2_fw(a.check_slot2_fw, slot))

    print("bench-media verdict:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
