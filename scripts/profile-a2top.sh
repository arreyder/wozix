#!/usr/bin/env bash
# Profile exact NMOS monitor functions with deterministic in-ROM BASIC entry.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
out=build/prof/a2top
image=build/bin/firmware/a2mon-top-s3
mkdir -p "$out/roms/apple2e"
# Fallback character ROM. Screen evidence comes from text memory.
truncate -s 4096 "$out/roms/apple2e/342-0133-a.chr"
defs=()
for label in crcinit crcbyte top_init top_on top_off top_tick; do
  addr=$(awk -v target=".$label" '$3 == target {print $2}' "$image.lbl")
  [[ $addr =~ ^[0-9A-F]{6}$ ]]
  define=${label//_/}
  defs+=(--asm-define "${define^^}=0x$addr")
done
toolchains/.install/cc65/bin/cl65 -t none --cpu 6502 -C firmware/a2mon/diskless.cfg \
  "${defs[@]}" -Wl -D,__MONBASE__=0x1000 -o "$out/fixture.bin" firmware/a2mon/profile.s
MAME_ROMPATH="roms/mame;$out/roms" scripts/emu-run.sh -d apple2e -p stock-nmos -o "$out/emu" -f 210 -k $'CALL 4096\n' \
  -e A2_POST_FRAMES=60 -e "A2_NMOS_MONITOR=$image.bin" -e A2_NMOS_ADDRESS=7000 \
  -e "A2_NMOS_FIXTURE=$out/fixture.bin" -e "A2_PROFILE=$out/trace" \
  -e A2_PROFILE_START=mark:1 -e A2_PROFILE_STOP=mark:8 -e A2_PROFILE_MEM=none
python3 - "$out/emu/result.json" <<'PY'
import json, sys
with open(sys.argv[1]) as f:
    result = json.load(f)
assert result["complete"] and bytes.fromhex(result["mailbox"]).startswith(b"A2LB\x02\x00\x00\x01A2TOP PROFILE"), result
marks = {value: seconds for value, seconds in result["marks"]}
for name, first in (("CRC 252 bytes", 1), ("Enable and initial paint", 3), ("18 field renders", 5), ("Restore text page", 7)):
    cycles = round((marks[first+1] - marks[first]) * result["cpu_clock"])
    print(f"{name:24s}  {cycles:6d} cycles")
PY
build/tools/a2prof -cpu 6502 -trace "$out/trace" -sym "$image.lbl" -image "$image.bin@7000" -mem none \
  -json "$out/summary.json" -annotate "$out/annotated.txt" -pprof "$out/profile.pb.gz"
