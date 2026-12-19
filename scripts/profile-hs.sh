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
python3 - "$out/annotated.txt" "$out/trace" "$image.lbl" <<'PY'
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
labels = {name.lstrip("."): int(address, 16)
          for _, address, name in (line.split() for line in open(sys.argv[3]))}
row = re.compile(r"^(\d+)\|.* ([0-9A-F]{4}): (.*)$")
rx_start = tx_start = None
tx_wait = in_tx = False
rx_max = tx_max = 0
for line in open(sys.argv[2]):
    m = row.match(line)
    if not m:
        continue
    tick, pc = int(m[1]), int(m[2], 16)
    op = m[3].strip()
    if pc == labels["hs_recv"]:
        rx_start = None
    if labels["hs_recv"] <= pc < labels["hs_rxdone"]:
        if op == "lda $c0b9" and rx_start is None:
            rx_start = tick
        if op == "lda $c0b8" and rx_start is not None:
            rx_max = max(rx_max, tick - rx_start)
            rx_start = None
    if pc == labels["hs_putraw"]:
        in_tx, tx_start = True, None
    if in_tx and op == "lda $c0b9" and tx_start is None:
        tx_start = tick
    if in_tx and op == "sta $c0b8" and tx_start is not None:
        tx_max = max(tx_max, tick - tx_start)
        in_tx = False
assert rx_max and tx_max, "no complete UART wait observed in the trace"
print(f"Longest RX poll-to-data span  {rx_max} emulated cycles, includes between-frame waits")
print(f"Longest TX poll-to-data span  {tx_max} emulated cycles")
PY
