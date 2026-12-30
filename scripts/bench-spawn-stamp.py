#!/usr/bin/env python3
"""A2-1186: deterministic a2emu65 A/B for PRC_STMP_BANK's 256-byte page copy.

Measures the shipped `lda FFP_SYSC_ENT,y / sta $FF00,y / iny / bne` loop and
the candidate 16x literal unroll that `os/maux/direct/kernel/
0029-A2-1186-spawn-bank-stamp-unroll.patch` installs in
`third_party/src/maux-patched/src/kernel/procspawn3.s`. The fixture
`os/maux/direct/test/spawn_stamp_bench.s` runs the full routine (the
production prologue and epilogue plus one of the two loop bodies; the base
operands are the production ones), re-reads the copied page through the
child bank's $FF00 window, and sums it into main $0400/$0401 for the host.

Every case runs twice; both --dump output and the profile bytes must be
identical. The harness also byte-compares each measured body with the built
kernel listing (--baseline-listing for the pre-patch build,
--candidate-listing otherwise, defaulting to the worktree's current build),
so the measured bytes are the production bytes.

usage: scripts/bench-spawn-stamp.py [--baseline-listing FILE]
       [--candidate-listing FILE] [--min-reduction 0.15] [--json OUT]
"""
import argparse
import gzip
import hashlib
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC65 = ROOT / "toolchains/.install/cc65/bin"
FIXTURE = ROOT / "os/maux/direct/test/spawn_stamp_bench.s"
CFG = ROOT / "os/maux/direct/test/spawn_stamp_bench.cfg"
DEFAULT_LISTING = ROOT / "build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt"

FFP_SYSC_ENT = 0x2348
BANK = 59
HALT_PC = 0x0500
DRIVER = 0x0300
PARAMS = 0x0010
MARK = 0x0014
SUM = 0x0400


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, **kw).stdout


def sha(data):
    return hashlib.sha256(data).hexdigest()


def pattern():
    return bytes((i * 0x59 + 0x2D) & 0xFF for i in range(256))


def expected_sum():
    p = bytearray(pattern())
    p[0x2E] = BANK               # the routine stamps BANK_ID last
    acc = 0
    for i, byte in enumerate(p):
        acc = (acc + (byte ^ i)) & 0xFFFF
    return acc


def assemble(work):
    obj = work / "bench.o"
    run([CC65 / "ca65", "-g", "--cpu", "65C02", "-o", obj, FIXTURE])
    lbl = work / "bench.lbl"
    run([CC65 / "ld65", "-C", CFG, "-Ln", lbl, "-o", work / "bench.bin", obj])
    labels = {}
    for line in lbl.read_text().splitlines():
        fields = line.split()
        if len(fields) >= 3 and fields[0] == "al":
            labels[fields[2].lstrip(".")] = int(fields[1], 16)
    return (work / "bench.bin").read_bytes(), labels


def listing_body(path, unrolled):
    """The procspawn3.s loop bytes from a Merlin build listing."""
    lines = Path(path).read_text().splitlines()
    want = "lda   FFP_SYSC_ENT+0,y" if unrolled else "lda   FFP_SYSC_ENT,y"
    start = end = None
    for i, ln in enumerate(lines):
        if "../kernel/procspawn3.s" in ln and want in ln and ": B9 " in ln:
            start = i
        if start is not None and "../kernel/procspawn3.s" in ln and \
                re.search(r": D0 [0-9A-F]{2}\s*\|.*bne", ln):
            end = i
            break
    if start is None or end is None:
        sys.exit("bench-spawn-stamp: loop not found in %s" % path)
    body = bytearray()
    for ln in lines[start:end + 1]:
        m = re.search(r"00/[0-9A-F]+ : ((?:[0-9A-F]{2} )+)\s+\|", ln)
        if m:
            body += bytes(int(x, 16) for x in m.group(1).split())
    return bytes(body)


def fixture_body(binary, labels, tag):
    return binary[labels[tag + "_body_start"] - DRIVER:
                  labels[tag + "_body_end"] - DRIVER]


def case(a2emu, work, kind, tag):
    (work / ("par-%s.bin" % tag)).write_bytes(bytes([kind]))
    command = [a2emu,
               "--load", "main:%#x:%s" % (DRIVER, work / "bench.bin"),
               "--load", "main:%#x:%s" % (PARAMS, work / ("par-%s.bin" % tag)),
               "--load", "main:%#x:%s" % (FFP_SYSC_ENT, work / "src.bin"),
               "--pc", hex(DRIVER), "--halt-pc", hex(HALT_PC),
               "--max-cycles", "1000000",
               "--dump", "main:%#x:1" % MARK,
               "--dump", "main:%#x:2" % SUM,
               "--dump", "main:%#x:256" % FFP_SYSC_ENT]
    plain = run(command)
    assert "HALT=HALT_PC" in plain, plain[-400:]
    dumps = dict(re.findall(r"^(main:\$[0-9A-F]+):((?: [0-9A-F]{2})+)",
                            plain, re.M))
    mark = bytes.fromhex(dumps["main:$0014"].replace(" ", ""))
    total = bytes.fromhex(dumps["main:$0400"].replace(" ", ""))
    source = bytes.fromhex(dumps["main:$2348"].replace(" ", ""))
    assert mark == b"\xA5", (tag, "mark", mark)
    assert source == pattern(), (tag, "source page changed")
    got_sum = total[0] | (total[1] << 8)
    assert got_sum == expected_sum(), (tag, "sum %04X != %04X" %
                                       (got_sum, expected_sum()))

    profiles = set()
    cycles = []
    for repeat in (1, 2):
        prof = work / ("prof-%s-%d.json" % (tag, repeat))
        out = run(command + ["--profile", prof])
        assert out == plain, (tag, "profile run changed output")
        data = prof.read_bytes()
        profiles.add(sha(data))
        samples = json.loads(gzip.decompress(data))["samples"] \
            if data[:2] == b"\x1f\x8b" else json.loads(data)["samples"]
        cycles.append(samples)
    assert len(profiles) == 1, (tag, "nondeterministic profile")
    return plain, cycles


def routine_cycles(samples, labels, prefix):
    lo, hi = labels[prefix + "_entry"], labels[prefix + "_entry_end"]
    body_lo, body_hi = labels[prefix + "_body_start"], labels[prefix + "_body_end"]
    total = body = 0
    for sample in samples:
        page, addr = sample["location"].split(":$")
        if page != "main":
            continue
        pc = int(addr, 16)
        if lo <= pc < hi:
            total += sample["cycles"]
            if body_lo <= pc < body_hi:
                body += sample["cycles"]
    return total, body


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline-listing", type=Path,
                        help="pre-patch MAUXPLAY.SYSTEM_Output.txt")
    parser.add_argument("--candidate-listing", type=Path,
                        default=DEFAULT_LISTING)
    parser.add_argument("--min-reduction", type=float, default=0.15)
    parser.add_argument("--json", type=Path)
    parser.add_argument("--work", type=Path)
    args = parser.parse_args()

    a2emu = shutil.which("a2emu65")
    assert a2emu, "a2emu65 not on PATH"
    work = args.work or Path(tempfile.mkdtemp(prefix="a21186-bench-"))
    work.mkdir(parents=True, exist_ok=True)
    binary, labels = assemble(work)
    (work / "src.bin").write_bytes(pattern())

    # body provenance against the built kernel listings
    base_body = listing_body(args.baseline_listing, False) \
        if args.baseline_listing else None
    cand_body = listing_body(args.candidate_listing, True)
    fix_base = fixture_body(binary, labels, "baseline")
    fix_cand = fixture_body(binary, labels, "candidate")
    if base_body is not None:
        assert fix_base == base_body, "baseline fixture body != built listing"
    assert fix_cand == cand_body, "candidate fixture body != built listing"

    rows = {}
    for tag, kind, prefix in (("baseline", 0, "baseline"),
                              ("candidate", 1, "candidate")):
        plain, samples = case(a2emu, work, kind, tag)
        total, body = routine_cycles(samples[0], labels, prefix)
        rows[tag] = {"routine_cycles": total, "body_cycles": body,
                     "run_cycles": int(re.search(r"cycles=(\d+)", plain).group(1))}
        # repeatability of the profile sums
        t2, b2 = routine_cycles(samples[1], labels, prefix)
        assert (t2, b2) == (total, body), (tag, "nondeterministic cycles")

    red = (rows["baseline"]["routine_cycles"] -
           rows["candidate"]["routine_cycles"]) / rows["baseline"]["routine_cycles"]
    bodysha = {"baseline": sha(fix_base), "candidate": sha(fix_cand)}
    print("PRC_STMP_BANK 256-byte page copy (a2emu65, main $0300 driver)")
    print("%-10s %12s %12s %10s" % ("variant", "routine cyc", "body cyc", "cyc/B"))
    for tag in ("baseline", "candidate"):
        print("%-10s %12d %12d %10.2f" %
              (tag, rows[tag]["routine_cycles"], rows[tag]["body_cycles"],
               rows[tag]["body_cycles"] / 256))
    print("%-10s %11.2f%%" % ("reduction", red * 100))
    print("%-10s %s" % ("body sha", bodysha))
    if args.json:
        args.json.write_text(json.dumps({
            "task": "A2-1186", "loop_bytes": 256,
            "rows": rows, "reduction": red, "body_sha256": bodysha,
            "baseline_listing": str(args.baseline_listing or "not supplied"),
            "candidate_listing": str(args.candidate_listing),
            "expected_sum": expected_sum(),
        }, indent=1) + "\n")
    if red < args.min_reduction:
        sys.exit("bench-spawn-stamp: reduction %.2f%% below %.0f%%" %
                 (red * 100, args.min_reduction * 100))


if __name__ == "__main__":
    main()
