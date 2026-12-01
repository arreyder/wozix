#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
variant=${1:-tcp}
out=build/prof/native-$variant-tcp-core
image=build/bin/firmware/a2mon-$variant-s3
entry=8400
limit=3000
fixture=()
if [[ $variant == ssc-streams ]]; then
  entry=8100
  limit=3700
  fixture=(--asm-define STREAM_FIXTURE)
fi
mkdir -p "$out/roms/apple2e"
truncate -s 4096 "$out/roms/apple2e/342-0133-a.chr"
python3 - "$out" "$variant" <<'PY'
import struct, sys
from pathlib import Path
out = Path(sys.argv[1])
stream = sys.argv[2] == "ssc-streams"
src, dst = bytes((10,77,0,1)), bytes((10,77,0,2))
def checksum(data):
    if len(data) & 1:
        data += b"\0"
    total = sum(struct.unpack("!"+"H"*(len(data)//2), data))
    while total >> 16:
        total = (total & 0xffff) + (total >> 16)
    return (~total) & 0xffff
def frame(seq, ack, flags, payload=b""):
    tcp = bytearray(struct.pack("!HHIIBBHHH", 38111, 8002 if stream else 80, seq, ack, 0x50, flags, 2048, 0, 0) + payload)
    struct.pack_into("!H", tcp, 16, checksum(src+dst+struct.pack("!BBH", 0, 6, len(tcp))+tcp))
    ip = bytearray(struct.pack("!BBHHHBBH", 0x45, 0, len(tcp)+20, 0, 0x4000, 64, 6, 0)+src+dst)
    struct.pack_into("!H", ip, 10, checksum(ip))
    return ip + tcp
out.joinpath("syn.bin").write_bytes(frame(0x44556677, 0, 2))
# A fresh firmware image starts at epoch 0. Init and the first allocation
# advance it to 2. The synthetic clock has not ticked.
data = bytes(range(200)) if stream else b"GET / HTTP/1.0\r\n\r\n"
out.joinpath("http.bin").write_bytes(frame(0x44556678, 0x42020001, 16, data))
PY
defs=()
for label in ipv4_packet ip_ptr tcp_init; do
  addr=$(awk -v target=".$label" '$3 == target {print $2}' "$image.lbl")
  [[ $addr =~ ^[0-9A-F]{6}$ ]]
  define=${label//_/}
  defs+=(--asm-define "${define^^}=0x$addr")
done
toolchains/.install/cc65/bin/cl65 -t none --cpu 6502 -C firmware/a2mon/diskless.cfg \
  "${defs[@]}" "${fixture[@]}" --bin-include-dir "$ROOT/$out" -Wl -D,__MONBASE__=0x1000 -o "$out/fixture.bin" firmware/net/tcp-profile.s
MAME_ROMPATH="roms/mame;$out/roms" scripts/emu-run.sh -d apple2e -p stock-nmos -o "$out/emu" -f 240 -k $'CALL 4096\n' \
  -e A2_POST_FRAMES=60 -e "A2_NMOS_MONITOR=$image.bin" -e "A2_NMOS_ADDRESS=$entry" -e "A2_NMOS_MAX=$limit" \
  -e "A2_NMOS_FIXTURE=$out/fixture.bin" -e "A2_PROFILE=$out/trace" \
  -e A2_PROFILE_START=mark:1 -e A2_PROFILE_STOP=mark:4 -e A2_PROFILE_MEM=none
python3 - "$out/emu/result.json" "$variant" <<'PY'
import json, sys
r=json.load(open(sys.argv[1]))
assert r["complete"] and bytes.fromhex(r["mailbox"]).startswith(b"A2LB\x02\x00\x00\x01TCP CORE PROFILE"), r
m = dict(r["marks"])
app = "200-byte echo receive and transmit construction" if sys.argv[2] == "ssc-streams" else "GET receive and HTTP/FIN construction"
for name, a, b in (("SYN receive and SYN-ACK construction", 1, 2), (app, 3, 4)):
    print(f"{name}  {round((m[b]-m[a])*r['cpu_clock'])} cycles")
PY
build/tools/a2prof -cpu 6502 -trace "$out/trace" -sym "$image.lbl" -image "$image.bin@$entry" -mem none \
  -json "$out/summary.json" -annotate "$out/annotated.txt" -pprof "$out/profile.pb.gz"
