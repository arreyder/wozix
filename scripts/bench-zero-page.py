#!/usr/bin/env python3
"""A2-1200: deterministic a2emu65 A/B for PRC_ZERO_PG's 256-byte zero page.

Measures the shipped `sta (K_CPY_PROC),y / iny` fill (bankcopy.s BC_ZPAGE,
the exec loader's warm-respawn zero page) against three patched-base
`stz abs,x` fills (stride 64/32/16) that `os/maux/direct/kernel/
0034-A2-1200-zero-page-fill.patch` installs in
`third_party/src/maux-patched/src/kernel/bankcopy.s`. The fixture
`os/maux/direct/test/zero_page_bench.s` runs the full production call
(PRC_ZERO_PG + BankCopyZ entry + BC_ZPAGE + restore) for each variant at
two destination alignments (page-contained and page-crossing), then the
host checks bank 59: the 256 bytes at LOAD_BASE+len are zero and every
guard byte survived.

Every case runs twice; both --dump output and the profile bytes must be
identical. The harness byte-compares the baseline body with the built
kernel listing (and each candidate body with --candidate-listing, the
patched build), so the measured bytes are the production bytes.

usage: scripts/bench-zero-page.py [--baseline-listing FILE]
       [--candidate-listing FILE] [--json OUT] [--work DIR]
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
FIXTURE = ROOT / "os/maux/direct/test/zero_page_bench.s"
CFG = ROOT / "os/maux/direct/test/zero_page_bench.cfg"
DEFAULT_LISTING = ROOT / "build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt"

BANK = 59
BASE = 0x0800
DRIVER = 0x0300
HALT_PC = 0x0F00
PARAMS = 0x0010
MARK = 0x0016
PATTERN_LEN = 0x300          # $0800..$0AFF

KINDS = (("baseline", 0, "baseline", "base"),
         ("stride64", 1, "c64", "c64"),
         ("stride32", 2, "c32", "c32"),
         ("stride16", 3, "c16", "c16"))
CASES = (("a5", 0x00A5), ("f0", 0x00F0))   # dest = BASE + len


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, **kw).stdout


def sha(data):
    return hashlib.sha256(data).hexdigest()


def pattern():
    return bytes((i * 0x37 + 0x5A) & 0xFF for i in range(PATTERN_LEN))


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
    """The BC_ZFILL loop bytes from a Merlin build listing."""
    lines = Path(path).read_text().splitlines()
    needle = ": 9E " if unrolled else ": 91 F7"
    start = end = None
    for i, ln in enumerate(lines):
        if start is None and "BC_ZFILL" in ln and needle in ln:
            start = i
        if start is not None and "bne   BC_ZFILL" in ln:
            end = i
            break
    if start is None or end is None:
        sys.exit("bench-zero-page: fill not found in %s" % path)
    body = bytearray()
    for ln in lines[start:end + 1]:
        m = re.search(r"00/[0-9A-F]+ : ((?:[0-9A-F]{2} )+)\s+\|", ln)
        if m:
            body += bytes(int(x, 16) for x in m.group(1).split())
    return bytes(body)


def fixture_body(binary, labels, tag):
    return binary[labels[tag + "_body_start"] - DRIVER:
                  labels[tag + "_body_end"] - DRIVER]


def one_case(a2emu, work, kind, ln, tag):
    # $10 kind, $12/$13 length, $17 bank
    params = bytes([kind, 0, ln & 0xFF, ln >> 8, 0, 0, 0, BANK])
    (work / "params.bin").write_bytes(params)
    command = [a2emu,
               "--load", "main:%#x:%s" % (DRIVER, work / "bench.bin"),
               "--load", "main:%#x:%s" % (PARAMS, work / "params.bin"),
               "--load", "aux%d:%#x:%s" % (BANK, BASE, work / "pat.bin"),
               "--pc", hex(DRIVER), "--halt-pc", hex(HALT_PC),
               "--max-cycles", "200000",
               "--dump", "main:%#x:1" % MARK,
               "--dump", "aux%d:%#x:%d" % (BANK, BASE, PATTERN_LEN)]
    plain = run(command)
    assert "HALT=HALT_PC" in plain, plain[-400:]
    dumps = dict(re.findall(r"^((?:main|aux\d+):\$[0-9A-F]+):((?: [0-9A-F]{2})+)",
                            plain, re.M))
    mark = bytes.fromhex(dumps["main:$0016"].replace(" ", ""))
    page = bytes.fromhex(dumps["aux59:$0800"].replace(" ", ""))
    assert mark == b"\xA5", (tag, "mark", mark)
    off = ln
    pat = pattern()
    assert page[:off] == pat[:off], (tag, "guard before changed")
    assert page[off:off + 256] == bytes(256), (tag, "dest not zeroed")
    assert page[off + 256:] == pat[off + 256:], (tag, "guard after changed")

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
    return plain, cycles, sha(page)


def routine_cycles(samples, labels, prefix, lbl, tag):
    ranges = ((labels[prefix + "_entry"], labels[prefix + "_entry_end"]),
              (labels["bankcopyz_" + lbl + "_entry"],
               labels["bankcopyz_" + lbl + "_entry_end"]))
    body_lo, body_hi = labels[tag + "_body_start"], labels[tag + "_body_end"]
    total = body = 0
    for sample in samples:
        page, addr = sample["location"].split(":$")
        if page != "main":
            continue
        pc = int(addr, 16)
        if any(lo <= pc < hi for lo, hi in ranges):
            total += sample["cycles"]
            if body_lo <= pc < body_hi:
                body += sample["cycles"]
    return total, body


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline-listing", type=Path,
                        default=DEFAULT_LISTING)
    parser.add_argument("--candidate-listing", type=Path,
                        help="patched MAUXPLAY.SYSTEM_Output.txt")
    parser.add_argument("--min-reduction", type=float, default=0.15)
    parser.add_argument("--json", type=Path)
    parser.add_argument("--work", type=Path)
    args = parser.parse_args()

    a2emu = shutil.which("a2emu65")
    assert a2emu, "a2emu65 not on PATH"
    work = args.work or Path(tempfile.mkdtemp(prefix="a21200-bench-"))
    work.mkdir(parents=True, exist_ok=True)
    binary, labels = assemble(work)
    (work / "pat.bin").write_bytes(pattern())

    base_body = listing_body(args.baseline_listing, False) \
        if args.baseline_listing else None
    cand_body = listing_body(args.candidate_listing, True) \
        if args.candidate_listing else None
    fix_base = fixture_body(binary, labels, "baseline")
    if base_body is not None:
        assert fix_base == base_body, "baseline fixture body != built listing"
    fix_cand = None
    if cand_body is not None:
        fix_cand = fixture_body(binary, labels, "c32")
        assert fix_cand == cand_body, "stride-32 fixture body != patched listing"

    rows = {}
    page_shas = {}
    for name, kind, tag, lbl in KINDS:
        for ctag, ln in CASES:
            plain, cycles, page_sha = one_case(a2emu, work, kind, ln,
                                               "%s-%s" % (tag, ctag))
            total, body = routine_cycles(cycles[0], labels, "zero_pg_" + lbl, lbl, tag)
            t2, b2 = routine_cycles(cycles[1], labels, "zero_pg_" + lbl, lbl, tag)
            assert (t2, b2) == (total, body), (tag, ctag, "nondeterministic")
            rows["%s-%s" % (tag, ctag)] = {
                "kind": name, "len": ln, "routine_cycles": total,
                "body_cycles": body,
                "run_cycles": int(re.search(r"cycles=(\d+)", plain).group(1)),
            }
            page_shas.setdefault(ctag, set()).add(page_sha)

    for ctag, shas in page_shas.items():
        assert len(shas) == 1, ("variants disagree on final memory",
                                ctag, shas)
    print("PRC_ZERO_PG 256-byte zero page (a2emu65, main $0300 driver)")
    print("%-14s %12s %12s %10s %10s" %
          ("variant", "routine cyc", "body cyc", "cyc/B", "reduction"))
    base = {ctag: rows["baseline-%s" % ctag]["routine_cycles"]
            for ctag, _ in CASES}
    out = {}
    for name, kind, tag, lbl in KINDS:
        entry = {}
        for ctag, ln in CASES:
            row = rows["%s-%s" % (tag, ctag)]
            red = (base[ctag] - row["routine_cycles"]) / base[ctag]
            entry[ctag] = {"routine_cycles": row["routine_cycles"],
                           "body_cycles": row["body_cycles"],
                           "run_cycles": row["run_cycles"],
                           "reduction": red}
            print("%-14s %12d %12d %10.2f %9.2f%%" %
                  ("%s/%s" % (name, ctag), row["routine_cycles"],
                   row["body_cycles"], row["body_cycles"] / 256, red * 100))
        out[name] = entry
    for ctag in sorted(page_shas):
        print("%-14s %s" % ("page sha " + ctag, page_shas[ctag].pop()))
    print("%-14s %s" % ("body sha", {"baseline": sha(fix_base),
                                     "stride32": sha(fix_cand)
                                     if fix_cand else "no listing"}))
    if args.json:
        args.json.write_text(json.dumps({
            "task": "A2-1200", "rows": out,
            "baseline_listing": str(args.baseline_listing or "not supplied"),
            "candidate_listing": str(args.candidate_listing or "not supplied"),
            "body_sha256": {"baseline": sha(fix_base),
                            "stride32": sha(fix_cand) if fix_cand else None},
        }, indent=1) + "\n")


if __name__ == "__main__":
    main()
