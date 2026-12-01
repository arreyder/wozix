#!/usr/bin/env bash
# Deterministic cycle profile of the EXPERIMENTAL high-speed engine in NMOS
# MAME: the fixed a2hs "profile" workload at 115200 between timing marks 1
# and 2, then a2prof. Results: build/prof/hs/{summary.json,annotated.txt,
# profile.pb.gz} and a per-path cycle summary on stdout.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
out=build/prof/hs
image=build/bin/firmware/a2mon-top-hs-s3
mkdir -p "$out"
rm -f "$out/trace"
A2_HS_PROFILE=1 build/tools/a2test emu -only a2mon-hs-profile
build/tools/a2prof -cpu 6502 -trace "$out/trace" -sym "$image.lbl" -image "$image.bin@9000" -mem none \
  -json "$out/summary.json" -annotate "$out/annotated.txt" -pprof "$out/profile.pb.gz"
python3 - "$out/annotated.txt" <<'PY'
import re, sys
rows = {}
for line in open(sys.argv[1]):
    m = re.match(r"\s+([0-9A-F]{4})\s+(\d+)\s+(\d+)\s+[\d.]+\s+\[\s*([\d-]+)\]\s+(.*)", line)
    if m:
        rows[int(m.group(1), 16)] = (int(m.group(2)), int(m.group(3)), m.group(5).strip())
print(f"traced instructions at {len(rows)} addresses")
for name, needle in (("RX data reads (lda $c0b8)", "lda $c0b8"), ("TX data writes (sta $c0b8)", "sta $c0b8")):
    n = sum(c for c, _, d in rows.values() if d == needle)
    print(f"{name:28s} {n}")
PY
