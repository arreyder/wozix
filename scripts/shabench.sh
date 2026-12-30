#!/usr/bin/env bash
# SHA-256 compression cycle benchmark (apps/bench/sha): build every variant
# for the host (oracle), sim65 (cc65) and mos-sim (LLVM-MOS at several -O
# levels), check the host's reference state against coreutils sha256sum's
# arithmetic (via Python's hashlib on the same blocks, without padding:
# compared through a full-message hash), and print cycles per block.
#   scripts/shabench.sh [BLOCKS]        build/reports/shabench.{txt,json}
#   scripts/shabench.sh --check         ... and compare with
#                                       benchmarks/shabench-baseline.json
#                                       (fail on > 2% more cycles or a
#                                       state mismatch)
#   scripts/shabench.sh --baseline      accept the current results
set -euo pipefail
mode=run
case ${1:-} in --check) mode=check; shift ;; --baseline) mode=baseline; shift ;; esac
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TC=$ROOT/toolchains/.install
B=$ROOT/build/shabench
N=${1:-4}
mkdir -p "$B" "$ROOT/build/reports"
S=$ROOT/apps/bench/sha
P=$ROOT/apps/bench/platform
SRC="$S/shabench.c $S/sha_ref.c $S/sha_opt.c"
gcc -O2 -DSHA_BLOCKS=$N -o "$B/host" $SRC "$P/platform_host.c"
"$B/host" > "$B/host.txt"
# Oracle: the message is the N blocks the driver builds; the state after
# them must equal hashlib's internal state, which we check by finishing the
# hash in Python from the driver's state is not possible -- instead compare
# a full SHA-256 of the same N blocks computed by the reference code path.
python3 - "$N" "$B/host.txt" <<'PY'
import sys, struct
n = int(sys.argv[1]); lines = open(sys.argv[2]).read().split("\n")
ref = [l for l in lines if l.startswith("ref ")][0].split()[1]
# independent SHA-256 compression in Python (FIPS 180-4) on the same blocks
K = [int(x,16) for x in """428a2f98 71374491 b5c0fbcf e9b5dba5 3956c25b 59f111f1 923f82a4 ab1c5ed5
d807aa98 12835b01 243185be 550c7dc3 72be5d74 80deb1fe 9bdc06a7 c19bf174 e49b69c1 efbe4786 0fc19dc6 240ca1cc
2de92c6f 4a7484aa 5cb0a9dc 76f988da 983e5152 a831c66d b00327c8 bf597fc7 c6e00bf3 d5a79147 06ca6351 14292967
27b70a85 2e1b2138 4d2c6dfc 53380d13 650a7354 766a0abb 81c2c92e 92722c85 a2bfe8a1 a81a664b c24b8b70 c76c51a3
d192e819 d6990624 f40e3585 106aa070 19a4c116 1e376c08 2748774c 34b0bcb5 391c0cb3 4ed8aa4a 5b9cca4f 682e6ff3
748f82ee 78a5636f 84c87814 8cc70208 90befffa a4506ceb bef9a3f7 c67178f2""".split()]
M = 0xffffffff
ror = lambda x, k: ((x >> k) | (x << (32 - k))) & M
h = [0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19]
for blk in range(n):
    d = bytes(((i*7 + blk*13 + 3) & 0xff) for i in range(64))
    w = list(struct.unpack(">16I", d))
    for i in range(16, 64):
        s0 = ror(w[i-15],7) ^ ror(w[i-15],18) ^ (w[i-15] >> 3)
        s1 = ror(w[i-2],17) ^ ror(w[i-2],19) ^ (w[i-2] >> 10)
        w.append((w[i-16] + s0 + w[i-7] + s1) & M)
    a,b,c,dd,e,f,g,hh = h
    for i in range(64):
        t1 = (hh + (ror(e,6)^ror(e,11)^ror(e,25)) + ((e&f)^(~e&g)) + K[i] + w[i]) & M
        t2 = ((ror(a,2)^ror(a,13)^ror(a,22)) + ((a&b)^(a&c)^(b&c))) & M
        hh,g,f,e,dd,c,b,a = g,f,e,(dd+t1)&M,c,b,a,(t1+t2)&M
    h = [(x+y)&M for x,y in zip(h,[a,b,c,dd,e,f,g,hh])]
want = "".join("%08x" % x for x in h)
if want != ref:
    sys.exit("shabench: host sha_ref %s != independent %s" % (ref, want))
print("oracle: host sha_ref matches an independent FIPS 180-4 compression (%d blocks)" % n)
PY
"$TC/cc65/bin/cl65" -t sim65c02 -Oirs -DSHA_BLOCKS=$N -o "$B/cc65.sim" $SRC "$P/platform_sim65.c"
{
  echo "# SHA-256 compression, cycles per 64-byte block ($N blocks); state checked against sha_ref"
  echo "## cc65 -Oirs (sim65)"
  "$TC/cc65/bin/sim65" "$B/cc65.sim"
  for o in Os O2 O3 Oz; do
    "$TC/llvm-mos/bin/mos-sim-clang" -mcpu=mos65c02 -$o -DSHA_BLOCKS=$N -o "$B/llvm-$o.sim" $SRC "$P/platform_mossim.c"
    echo "## llvm-mos -$o (mos-sim)"
    "$TC/llvm-mos/bin/mos-sim" --cmos "$B/llvm-$o.sim"
  done
} > "$ROOT/build/reports/shabench.txt"
sed 's/ [0-9a-f]\{64\} / /' "$ROOT/build/reports/shabench.txt"
python3 - "$ROOT/build/reports/shabench.txt" "$ROOT/build/reports/shabench.json" "$N" "$(grep '^ref ' "$B/host.txt" | cut -d' ' -f2)" <<'PY'
import json, sys
txt, out, n, want = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
rows, build = [], None
for line in open(txt):
    f = line.split()
    if line.startswith("## "):
        build = " ".join(f[1:3])
    elif len(f) == 3 and len(f[1]) == 64:
        rows.append({"build": build, "variant": f[0], "cycles_per_block": int(f[2]), "state_ok": f[1] == want})
json.dump({"blocks": n, "host_state": want, "rows": rows}, open(out, "w"), indent=1)
bad = [r for r in rows if not r["state_ok"]]
if bad:
    sys.exit("shabench: wrong state from %s" % bad)
PY
base=$ROOT/benchmarks/shabench-baseline.json
if [[ $mode == baseline ]]; then cp "$ROOT/build/reports/shabench.json" "$base"; echo "baseline written: $base"; fi
if [[ $mode == check ]]; then
python3 - "$base" "$ROOT/build/reports/shabench.json" <<'PY'
import json, sys
b = {(r["build"], r["variant"]): r for r in json.load(open(sys.argv[1]))["rows"]}
fail = 0
for r in json.load(open(sys.argv[2]))["rows"]:
    k = (r["build"], r["variant"]); o = b.get(k)
    if not o:
        print("NEW   %-26s %-4s %8d" % (k[0], k[1], r["cycles_per_block"])); continue
    d = (r["cycles_per_block"] - o["cycles_per_block"]) / o["cycles_per_block"] * 100
    st = "ok" if d <= 2.0 else "REGRESSED"
    fail |= d > 2.0
    print("%-9s %-26s %-4s %8d -> %8d  %+6.2f%%" % (st, k[0], k[1], o["cycles_per_block"], r["cycles_per_block"], d))
sys.exit(1 if fail else 0)
PY
fi
