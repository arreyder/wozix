#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
variant=${1:-ipv4}
out=build/prof/native-$variant
image=build/bin/firmware/a2mon-$variant-s3
entry=9000
if [[ $variant == tcp* ]]; then entry=8400; out+="-ip-core"; fi
mkdir -p "$out/roms/apple2e"
# The fixture reads the original ROM BASIC and uses no character glyphs.
truncate -s 4096 "$out/roms/apple2e/342-0133-a.chr"
defs=()
for label in ipv4_packet ip_ptr; do
  address=$(awk -v target=".$label" '$3 == target {print $2}' "$image.lbl")
  [[ $address =~ ^[0-9A-F]{6}$ ]]
  define=${label//_/}
  defs+=(--asm-define "${define^^}=0x$address")
done
toolchains/.install/cc65/bin/cl65 -t none --cpu 6502 -C firmware/a2mon/diskless.cfg \
  "${defs[@]}" -Wl -D,__MONBASE__=0x1000 -o "$out/fixture.bin" firmware/net/profile.s
MAME_ROMPATH="roms/mame;$out/roms" scripts/emu-run.sh -d apple2e -p stock-nmos -o "$out/emu" -f 210 -k $'CALL 4096\n' \
  -e A2_POST_FRAMES=60 -e "A2_NMOS_MONITOR=$image.bin" -e A2_NMOS_ADDRESS=$entry -e A2_NMOS_MAX=3000 \
  -e "A2_NMOS_FIXTURE=$out/fixture.bin" -e "A2_PROFILE=$out/trace" \
  -e A2_PROFILE_START=mark:1 -e A2_PROFILE_STOP=mark:8 -e A2_PROFILE_MEM=none
python3 - "$out/emu/result.json" <<'PY'
import json, sys
with open(sys.argv[1]) as f:
    result = json.load(f)
assert result["complete"] and bytes.fromhex(result["mailbox"]).startswith(b"A2LB\x02\x00\x00\x01IPV4 PROFILE"), result
marks = {value: seconds for value, seconds in result["marks"]}
for size, first in zip((28, 84, 239, 240), (1, 3, 5, 7)):
    cycles = round((marks[first + 1] - marks[first]) * result["cpu_clock"])
    print(f"{size:3d} IPv4 bytes  {cycles:6d} cycles")
PY
build/tools/a2prof -cpu 6502 -trace "$out/trace" -sym "$image.lbl" -image "$image.bin@$entry" -mem none \
  -json "$out/summary.json" -annotate "$out/annotated.txt" -pprof "$out/profile.pb.gz"
