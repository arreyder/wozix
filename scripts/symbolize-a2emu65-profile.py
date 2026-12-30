#!/usr/bin/env python3
"""Convert bank-qualified a2emu65 JSON to symbolized folded cycle counts."""
import argparse
from collections import Counter
import json
from pathlib import Path
import runpy

TRACER = Path(__file__).resolve().parents[2] / "tools/a2trace-sym.py"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", type=Path)
    parser.add_argument("--symbols", action="append", default=[], metavar="REGION:START:END:FILE",
                        help="symbol file for a mapped region and a half-open hex PC range")
    parser.add_argument("--top", type=int, help="print this many locations by cycle count")
    parser.add_argument("--tracer", type=Path, default=TRACER)
    args = parser.parse_args()

    try:
        spaces = []
        if args.symbols:
            tracer = runpy.run_path(str(args.tracer))
        for spec in args.symbols:
            region, start, end, filename = spec.split(":", 3)
            path = Path(filename)
            if not path.is_file():
                raise ValueError(f"{path}: missing symbol file")
            lo, hi = int(start, 16), int(end, 16)
            if not 0 <= lo < hi <= 0x10000:
                raise ValueError(f"{spec}: invalid address window")
            if any(region == r and lo < b and a < hi for r, a, b, _ in spaces):
                raise ValueError(f"{spec}: overlapping symbol windows")
            space = tracer["SymSpace"](path.stem)
            if path.suffix == ".lbl":
                parse = tracer["parse_ca65_lbl"]
            elif path.suffix == ".map":
                parse = tracer["parse_lld_map"]
            else:
                parse = tracer["parse_merlin"]
            parse(path, space)
            space.entries = [entry for entry in space.entries if lo <= entry[0] < hi]
            space.finalize()
            if not space.entries:
                raise ValueError(f"{spec}: no symbols in address window")
            spaces.append((region, lo, hi, space))

        profile = json.loads(args.profile.read_text())
        folded = Counter()
        for sample in profile["samples"]:
            location = sample["location"]
            region, address = location.split(":$")
            pc = int(address, 16)
            for r, lo, hi, space in spaces:
                if region == r and lo <= pc < hi:
                    symbol = space.lookup(pc)
                    if symbol:
                        location += " " + symbol
                    break
            folded[location] += sample["cycles"]
        if sum(folded.values()) != profile["cycles"]:
            raise ValueError("sample sum differs from profile cycle total")
        if args.top is None:
            for location in sorted(folded):
                print(f"{location} {folded[location]}")
        else:
            for location, cycles in sorted(folded.items(), key=lambda x: (-x[1], x[0]))[:args.top]:
                print(f"{cycles:10} {cycles / profile['cycles']:7.2%}  {location}")
    except (OSError, ValueError, KeyError) as exc:
        parser.exit(1, f"symbolize profile: {exc}\n")


if __name__ == "__main__":
    main()
