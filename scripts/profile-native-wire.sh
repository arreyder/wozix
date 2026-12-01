#!/usr/bin/env bash
# Deterministic frame processing and hardware TX on the stock NMOS driver.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
variant=${1:-ipv4}
out=build/prof/native-wire-$variant
image=build/bin/firmware/a2mon-$variant-s3
entry=9000
proto=17
if [[ $variant == tcp* ]]; then entry=8400; proto=6; fi
mkdir -p "$out/roms/apple2e" "$out/roms/a2ssc"
truncate -s 4096 "$out/roms/apple2e/342-0133-a.chr"
truncate -s 2048 "$out/roms/a2ssc/341-0065-a.bin"
python3 - "$out/request.bin" "$proto" <<'PY'
import binascii, struct, sys
from pathlib import Path
def checksum(data):
    if len(data) & 1:
        data += b"\0"
    total = sum(struct.unpack("!" + "H" * (len(data) // 2), data))
    while total >> 16:
        total = (total & 0xffff) + (total >> 16)
    return (~total) & 0xffff
proto = int(sys.argv[2])
src, dst = bytes((10,77,0,1)), bytes((10,77,0,2))
if proto == 17:
    body = bytearray(struct.pack("!HHHH", 2000, 7, 64, 0) + bytes(range(56)))
    offset = 6
else:
    body = bytearray(struct.pack("!HHIIBBHHH", 38111, 80, 0x44556677, 0, 0x50, 2, 2048, 0, 0))
    offset = 16
struct.pack_into("!H", body, offset, checksum(src + dst + struct.pack("!BBH", 0, proto, len(body)) + body))
header = bytearray(struct.pack("!BBHHHBBH", 0x45, 0, len(body)+20, 0, 0x4000, 64, proto, 0) + src + dst)
struct.pack_into("!H", header, 10, checksum(header))
frame = bytes((1, 15, len(header)+len(body))) + header + body
frame += struct.pack("<H", binascii.crc_hqx(frame, 0xffff))
Path(sys.argv[1]).write_bytes(b"\x7e" + frame.replace(b"\x7d", b"\x7d\x5d").replace(b"\x7e", b"\x7d\x5e"))
PY
defs=()
for label in feed frame; do
  address=$(awk -v key=".$label" '$3 == key {print $2}' "$image.lbl")
  [[ $address =~ ^[0-9A-F]{6}$ ]]
  defs+=(--asm-define "${label^^}=0x$address")
done
toolchains/.install/cc65/bin/cl65 -t none --cpu 6502 -C firmware/a2mon/diskless.cfg \
  "${defs[@]}" --bin-include-dir "$ROOT/$out" -Wl -D,__MONBASE__=0x1000 -o "$out/fixture.bin" firmware/net/wire-profile.s
MAME_ROMPATH="roms/mame;$out/roms" scripts/emu-run.sh -d apple2e -p wire-nmos -o "$out/emu" -f 240 -k $'CALL 4096\n' \
  -e A2_POST_FRAMES=45 -e "A2_NMOS_MONITOR=$image.bin" -e "A2_NMOS_ADDRESS=$entry" -e A2_NMOS_MAX=3000 \
  -e "A2_NMOS_FIXTURE=$out/fixture.bin" -e "A2_PROFILE=$out/trace" \
  -e A2_PROFILE_START=mark:1 -e A2_PROFILE_STOP=mark:3 -e A2_PROFILE_MEM=io
python3 - "$out/emu/result.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
assert r["complete"] and bytes.fromhex(r["mailbox"]).startswith(b"A2LB\x02\x00\x00\x01WIRE PROFILE"), r
m = dict(r["marks"])
for name, a, b in (("Frame receive and CRC without UART waiting",1,2), ("Packet processing and SSC reply",2,3)):
    print(f"{name}  {round((m[b]-m[a])*r['cpu_clock'])} cycles")
PY
build/tools/a2prof -cpu 6502 -trace "$out/trace" -sym "$image.lbl" -image "$image.bin@$entry" -mem io \
  -json "$out/summary.json" -annotate "$out/annotated.txt" -pprof "$out/profile.pb.gz"
