#!/bin/sh
# A2-1567: HOST loopback suite for /bin/wpuctl.
# Runs the wpuctl core against wpu_rp2350_bridge + wpu-runtime (plain and
# ASan/UBSan via the firmware Makefile), the existing test_wpu /
# wpu-runtime / wpu-bridge suites, and the guest binary's -h/--help
# exit-0 contract (host-compiled; help returns before any slot access).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
# A2-2080: every bare mktemp below lands in one scratch root that an EXIT
# trap removes on PASS, FAIL and signals; ASan/UBSan crashes leave no core.
ulimit -c 0
A2_WPUCTL_SCRATCH=$(mktemp -d "${TMPDIR:-/tmp}/a2-wpuctl-host.XXXXXX")
trap 'rm -rf "$A2_WPUCTL_SCRATCH"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP
TMPDIR=$A2_WPUCTL_SCRATCH
export TMPDIR

fail() {
    echo "test-wpuctl-host: FAIL $*" >&2
    exit 1
}

echo "== wpuctl loopback + test_wpu (plain + ASan/UBSan) =="
make -C firmware/wpu-rp2350 test

echo "== wpu-runtime + wpu-bridge (plain + ASan/UBSan) =="
make -C firmware/wpu-runtime test
( cd firmware/wpu-runtime && make test-asan )

echo "== wpu-fpga a2trace CLI (needed by the trace e2e) =="
make -C firmware/wpu-fpga test >/dev/null

echo "== wpuctl -h/--help exit 0 (host-compiled guest main) =="
mkdir -p build/wpuctl-host
cc -std=c11 -O2 -Wall -Wextra -Werror -DWCTL_HOST_PIPE -Iapps/maux \
    apps/maux/wpuctl.c -o build/wpuctl-host/wpuctl_host
build/wpuctl-host/wpuctl_host -h >/dev/null
build/wpuctl-host/wpuctl_host --help >/dev/null
build/wpuctl-host/wpuctl_host -h | head -n 1
build/wpuctl-host/wpuctl_host trace -h >/dev/null

echo "== wpuctl trace e2e: real CLI -> WSP -> a2trace verify/stats/diff =="
E2E=build/wpuctl-host/trace-e2e
A2TRACE=firmware/wpu-fpga/build/a2trace
PACK=firmware/wpu-runtime/build/wpu-pack
rm -rf "$E2E"
mkdir -p "$E2E"

echo "== wpu-pack + external .wmod fixtures (A2-1596) =="
"$PACK" build sum "$E2E/sum.wmod" >"$E2E/pack-sum.out" || fail "wpu-pack build sum"
grep -q '^pack name=sum .* verify=ok selftest=0 ' "$E2E/pack-sum.out" ||
    fail "wpu-pack sum self-test"
"$PACK" inspect "$E2E/sum.wmod" >"$E2E/sum.inspect" || fail "inspect sum"
grep -q 'module_id=0x0000a250' "$E2E/sum.inspect" || fail "inspect id"
grep -q 'verify=ok$' "$E2E/sum.inspect" || fail "inspect verdict"
"$PACK" build xor "$E2E/xor.wmod" >/dev/null || fail "wpu-pack build xor"
"$PACK" build crc32 "$E2E/crc32.wmod" >/dev/null || fail "wpu-pack crc32"
"$PACK" bad magic "$E2E/bad-magic.wmod" >/dev/null || fail "bad magic fixture"
"$PACK" bad crc "$E2E/bad-crc.wmod" >/dev/null || fail "bad crc fixture"
"$PACK" bad truncated "$E2E/bad-trunc.wmod" >/dev/null || fail "bad trunc fixture"
"$PACK" bad oversize "$E2E/big.wmod" >/dev/null || fail "oversize fixture"
if "$PACK" inspect "$E2E/bad-crc.wmod" >/dev/null 2>&1; then
    fail "wpu-pack inspect accepted a corrupt fixture"
fi
dump=$(mktemp -d)
WPUCTL_DUMP_BUILTIN_DIR="$dump" \
    firmware/wpu-rp2350/build/test_wpuctl_loopback_plain \
    firmware/wpu-rp2350/build/workloads >/dev/null
cmp "$E2E/sum.wmod" "$dump/sum.wpu" || fail "packed sum != SDK builtin"
rm -rf "$dump"

# A2-1598 payload files for `wpuctl exec --file`: 512/1024/4096 B plus an
# over-limit file; expected sums/crc32 are computed independently here.
python3 -I -B - "$E2E" <<'PY'
import os, struct, sys, zlib
d = sys.argv[1]
def mk(name, n):
    data = bytes(((i * 13 + 5) & 0xFF) for i in range(n))
    with open(os.path.join(d, name), "wb") as f:
        f.write(data)
    return data
p512 = mk("p512.bin", 512)
p1024 = mk("p1024.bin", 1024)
p4096 = mk("p4096.bin", 4096)
with open(os.path.join(d, "pbig.bin"), "wb") as f:
    f.write(b"\x00" * 4097)
with open(os.path.join(d, "stream.expected"), "w") as f:
    f.write("sum512=%d\n" % sum(p512))
    f.write("sum1024=%d\n" % sum(p1024))
    f.write("sum4096=%d\n" % sum(p4096))
    f.write("crc1024=%d\n" % zlib.crc32(p1024))

# A2-1607 unpadded variable-length transforms: the module reports the
# actual produced length, which differs from in_len and max_out.
def rle_pairs(data):
    out = bytearray()
    i = 0
    while i < len(data):
        b = data[i]
        run = 1
        while i + run < len(data) and run < 255 and data[i + run] == b:
            run += 1
        out += bytes((run, b))
        i += run
    return bytes(out)

raw1008 = bytes(i // 16 for i in range(1008))
comp1008 = rle_pairs(raw1008)
raw3072 = bytes(i // 16 for i in range(3072))
comp3072 = rle_pairs(raw3072)
with open(os.path.join(d, "raw1008.bin"), "wb") as f:
    # the compress module input is u32 LE payload length + payload
    f.write(struct.pack("<I", len(raw1008)))
    f.write(raw1008)
with open(os.path.join(d, "comp1008_ref.bin"), "wb") as f:
    f.write(comp1008)
with open(os.path.join(d, "raw3072.bin"), "wb") as f:
    f.write(raw3072)
with open(os.path.join(d, "rle_comp.bin"), "wb") as f:
    f.write(struct.pack("<I", len(comp3072)))
    f.write(comp3072)
with open(os.path.join(d, "rle.expected"), "w") as f:
    f.write("comp1008=%d\ncomp3072=%d\n" % (len(comp1008), len(comp3072)))

# A2-1610 full 4 KiB round-trip: 4092 B raw -> 512 B compressed -> 4092 B
raw4092 = bytes(i // 16 for i in range(4092))
comp4092 = rle_pairs(raw4092)
with open(os.path.join(d, "raw4092_ref.bin"), "wb") as f:
    f.write(raw4092)
with open(os.path.join(d, "comp4092_ref.bin"), "wb") as f:
    f.write(comp4092)
with open(os.path.join(d, "raw4092.bin"), "wb") as f:
    f.write(struct.pack("<I", len(raw4092)))
    f.write(raw4092)
with open(os.path.join(d, "comp4092.bin"), "wb") as f:
    f.write(struct.pack("<I", len(comp4092)))
    f.write(comp4092)
PY

if ! firmware/wpu-rp2350/build/host_trace_device build/wpuctl-host/wpuctl_host \
    "$E2E" "$E2E/sum.wmod" "$E2E/xor.wmod" "$E2E/crc32.wmod" \
    "$E2E/bad-magic.wmod" "$E2E/bad-crc.wmod" "$E2E/bad-trunc.wmod" \
    "$E2E/big.wmod" "$E2E/p512.bin" "$E2E/p1024.bin" "$E2E/p4096.bin" \
    "$E2E/pbig.bin" firmware/wpu-runtime/build/workloads/rle_decompress.wpu \
    "$E2E/rle_comp.bin" firmware/wpu-runtime/build/workloads/adler32.wpu \
    firmware/wpu-runtime/build/workloads/rle_compress.wpu "$E2E/raw1008.bin" \
    "$E2E/raw4092.bin" "$E2E/comp4092.bin" >"$E2E/harness.log" 2>&1; then
    cat "$E2E/harness.log"
    fail "host_trace_device exited nonzero"
fi
cat "$E2E/harness.log"
grep -q '^host_trace_device: .* 0 failures$' "$E2E/harness.log" ||
    fail "harness reported failures"
grep -q 'result 477' "$E2E/harness.log" || fail "module exec result"
cmp "$E2E/drained.a2tr" "$E2E/expected.a2tr"
"$A2TRACE" verify "$E2E/drained.a2tr"
"$A2TRACE" info "$E2E/drained.a2tr" >"$E2E/drained.info"
grep -q '^verdict=ok framing=ok$' "$E2E/drained.info" || fail "drained verdict"
grep -q 'irq_to_rti=valid' "$E2E/drained.info" || fail "drained irq pair"
grep -q 'rti_fetches=1' "$E2E/drained.info" || fail "drained rti count"

echo "== combined WSP_SVC_MOD + WSP_SVC_TRACE (A2-1593) =="
cmp "$E2E/combined1.a2tr" "$E2E/combined1.expected.a2tr"
cmp "$E2E/combined2.a2tr" "$E2E/combined2.expected.a2tr"
cmp "$E2E/combined1.a2tr" "$E2E/combined2.a2tr"
"$A2TRACE" verify "$E2E/combined1.a2tr" >"$E2E/combined1.verify"
grep -q '^verdict=ok ' "$E2E/combined1.verify" || fail "combined verify"
"$A2TRACE" stats "$E2E/combined1.a2tr" >"$E2E/combined1.stats"
grep -q '^stats file=.* records=118 opcode_fetches=43$' "$E2E/combined1.stats" ||
    fail "combined stats summary"
grep -q '^irq_events=10 irq_rti_count=1 irq_rti_min=16 irq_rti_max=16 irq_rti_mean=16$' \
    "$E2E/combined1.stats" || fail "combined stats irq aggregate"
grep -q '^top_pc 0x031c 7$' "$E2E/combined1.stats" || fail "combined top pc"
"$A2TRACE" stats --json "$E2E/combined1.a2tr" >"$E2E/combined1.json"
grep -q '"records":118,"opcode_fetches":43' "$E2E/combined1.json" ||
    fail "combined stats json summary"
grep -q '"irq_rti_count":1,"irq_rti_min":16,"irq_rti_max":16,"irq_rti_mean":16' \
    "$E2E/combined1.json" || fail "combined stats json irq"
"$A2TRACE" diff "$E2E/combined1.a2tr" "$E2E/combined2.a2tr" \
    >"$E2E/combined1.diff"
grep -q '^diff=identical ' "$E2E/combined1.diff" || fail "combined diff identical"

cp "$E2E/combined1.a2tr" "$E2E/divergent.a2tr"
printf '\377' | dd of="$E2E/divergent.a2tr" bs=1 seek=$((48 + 6)) \
    conv=notrunc 2>/dev/null
if "$A2TRACE" diff "$E2E/combined1.a2tr" "$E2E/divergent.a2tr" \
    >"$E2E/divergent.out" 2>&1; then
    fail "divergent diff exited 0"
fi
grep -q '^diff=divergent files=.* first_index=0 ' "$E2E/divergent.out" ||
    fail "divergent verdict"
head -c 20 "$E2E/combined1.a2tr" >"$E2E/trunc.a2tr"
if "$A2TRACE" diff "$E2E/combined1.a2tr" "$E2E/trunc.a2tr" \
    >"$E2E/invalid.out" 2>&1; then
    fail "invalid diff exited 0"
fi
grep -q '^diff=invalid file=.* reason=trunc-header$' "$E2E/invalid.out" ||
    fail "invalid verdict"

echo "== external .wmod load/list/exec + rejection (A2-1596) =="
grep -q 'loaded module 0x0000a250' "$E2E/harness.log" ||
    fail "packed .wmod load"
grep -q '^modules 1$' "$E2E/harness.log" || fail "packed list count"
grep -q 'slot 0 id 0x0000a250 code 16 ' "$E2E/harness.log" ||
    fail "packed list entry"
grep -q 'result 477' "$E2E/harness.log" || fail "packed exec result"
grep -q 'wpuctl: load rejected: verify' "$E2E/harness.log" ||
    fail "corrupt .wmod rejection"
grep -q 'cannot read .*big.wmod (too large)' "$E2E/harness.log" ||
    fail "oversize .wmod rejection"

echo "== multi-module coexistence + bad-.wmod matrix (A2-1597) =="
grep -q '^modules 3$' "$E2E/harness.log" || fail "multi list count 3"
grep -q '^modules 2$' "$E2E/harness.log" || fail "multi list count 2"
grep -q 'result 49 (0x00000031)' "$E2E/harness.log" || fail "xor result"
grep -q 'result 3421780262 (0xcbf43926)' "$E2E/harness.log" ||
    fail "crc32 result"
[ "$(grep -c 'load rejected: verify' "$E2E/harness.log")" = 3 ] ||
    fail "expected 3 verifier rejections"
[ "$(grep -c 'big.wmod (too large)' "$E2E/harness.log")" = 1 ] ||
    fail "expected 1 oversize rejection"
cmp "$E2E/multi.a2tr" "$E2E/multi.expected.a2tr"
"$A2TRACE" verify "$E2E/multi.a2tr" >"$E2E/multi.verify"
grep -q '^verdict=ok ' "$E2E/multi.verify" || fail "multi verify"
"$A2TRACE" stats "$E2E/multi.a2tr" |
    grep -q ' records=118 opcode_fetches=43$' || fail "multi stats"

echo "== exec --file streaming (A2-1598) =="
sum512=$(sed -n 's/^sum512=//p' "$E2E/stream.expected")
sum1024=$(sed -n 's/^sum1024=//p' "$E2E/stream.expected")
sum4096=$(sed -n 's/^sum4096=//p' "$E2E/stream.expected")
crc1024=$(sed -n 's/^crc1024=//p' "$E2E/stream.expected")
grep -q "result $sum512 " "$E2E/harness.log" || fail "exec --file 512"
grep -q "result $sum1024 " "$E2E/harness.log" || fail "exec --file 1024"
grep -q "result $sum4096 " "$E2E/harness.log" || fail "exec --file 4096"
grep -q "result $crc1024 " "$E2E/harness.log" || fail "exec --file crc32"
grep -q 'cannot read exec input .*pbig.bin (too large)' "$E2E/harness.log" ||
    fail "exec --file >4096 rejection"

echo "== exec --out staged output (A2-1602) =="
cmp -n 252 "$E2E/p512.bin" "$E2E/out252.bin" || fail "out 252 inline"
cmp -n 253 "$E2E/p512.bin" "$E2E/out253.bin" || fail "out 253 staged"
cmp "$E2E/p4096.bin" "$E2E/out4096.bin" || fail "out 4096 staged"
cmp "$E2E/comp1008_ref.bin" "$E2E/comp_out.bin" ||
    fail "RLE compress actual length"
cmp "$E2E/raw3072.bin" "$E2E/rle_out.bin" ||
    fail "RLE decompress actual length"
cmp "$E2E/comp4092_ref.bin" "$E2E/comp4k.bin" ||
    fail "4K RLE compress actual length"
cmp "$E2E/raw4092_ref.bin" "$E2E/raw4k.bin" ||
    fail "4K RLE decompress actual length"
[ ! -s "$E2E/out_bad.bin" ] || fail "mem_ceiling rejection must write nothing"
[ ! -e "$E2E/bad0.bin" ] || fail "--out-len 0 must not create a file"
[ ! -e "$E2E/bad4097.bin" ] || fail "--out-len 4097 must not create a file"
cmp "$E2E/packed1.a2tr" "$E2E/packed1.expected.a2tr"
cmp "$E2E/packed2.a2tr" "$E2E/packed2.expected.a2tr"
cmp "$E2E/packed1.a2tr" "$E2E/packed2.a2tr"
"$A2TRACE" diff "$E2E/packed1.a2tr" "$E2E/packed2.a2tr" |
    grep -q '^diff=identical ' || fail "packed cross-run diff"
"$A2TRACE" stats --json "$E2E/packed1.a2tr" |
    grep -q '"records":118,"opcode_fetches":43' || fail "packed stats"

echo "wpuctl trace e2e: PASS (trace-only + combined MOD/TRACE + packed .wmod verified by a2trace)"

echo "== wpuctl slot-address math + softswitch trap (A2-1824) =="
cc -std=c11 -O2 -Wall -Wextra -Werror -Iapps/maux \
    apps/maux/wpuctl_slot_host_test.c -o build/wpuctl-host/wpuctl_slot_test
build/wpuctl-host/wpuctl_slot_test
cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -Iapps/maux \
    apps/maux/wpuctl_slot_host_test.c -o build/wpuctl-host/wpuctl_slot_test_asan
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
    build/wpuctl-host/wpuctl_slot_test_asan

echo "== wpuctl slot-I/O single-bus-cycle check (A2-1571) =="
python3 -I -B scripts/check-wpuctl-slotio.py --self-test
if [ -f build/bin/maux-llvm/wpuctl.bin.elf ]; then
    python3 -I -B scripts/check-wpuctl-slotio.py
else
    echo "slotio: SKIP (build/bin/maux-llvm/wpuctl.bin.elf not built; run a2build-fast <root> wpuctl)"
fi

echo "== stage-preflight direct-image hint (A2-1571) =="
hint_out=$(mktemp)
. scripts/lib/stage-preflight.sh
stage_preflight_direct_image_hint "$(mktemp -d)" 2>"$hint_out" || true
grep -q "os/maux/build.sh patched" "$hint_out"
grep -q "third_party/src/maux" "$hint_out"
grep -q "MAUXPLAY.SYSTEM" "$hint_out"
rm -f "$hint_out"
echo "preflight hint: PASS"

echo "== stage-preflight clean-seed helper (A2-1572) =="
seed_src=$(mktemp -d)
seed_dst=$(mktemp -d)
mkdir -p "$seed_src/third_party/src/maux/.git/worktrees/wt" \
         "$seed_src/third_party/src/maux-patched/build"
printf 'pristine\n' > "$seed_src/third_party/src/maux/file.c"
printf 'junk\n' > "$seed_src/third_party/src/maux/.git/worktrees/wt/HEAD"
printf 'patched\n' > "$seed_src/third_party/src/maux-patched/build/play.po"
stage_preflight_seed_maux_tree "$seed_dst" "$seed_src"
test "$(cat "$seed_dst/third_party/src/maux/file.c")" = "pristine"
test "$(cat "$seed_dst/third_party/src/maux-patched/build/play.po")" = "patched"
test ! -e "$seed_dst/third_party/src/maux/.git"
test ! -e "$seed_dst/third_party/src/maux-patched/.git"
rm -rf "$seed_src" "$seed_dst"

# --git mode: real repo/worktree inside the destination, tip preserved,
# no .git pointer references the source root.
seed_src=$(mktemp -d)
seed_dst=$(mktemp -d)
mkdir -p "$seed_src/third_party/src/maux"
git -C "$seed_src/third_party/src/maux" init -q
git -C "$seed_src/third_party/src/maux" -c user.name=t -c user.email=t@t commit -q --allow-empty -m base
printf 'pristine\n' > "$seed_src/third_party/src/maux/file.c"
git -C "$seed_src/third_party/src/maux" add -A
git -C "$seed_src/third_party/src/maux" -c user.name=t -c user.email=t@t commit -qm base
git -C "$seed_src/third_party/src/maux" worktree add -q --detach \
    "$seed_src/third_party/src/maux-patched" HEAD
printf 'patched\n' > "$seed_src/third_party/src/maux-patched/build-marker"
mkdir -p "$seed_src/third_party/src/maux-patched/build"
printf 'patched\n' > "$seed_src/third_party/src/maux-patched/build/play.po"
git -C "$seed_src/third_party/src/maux-patched" add -A
git -C "$seed_src/third_party/src/maux-patched" -c user.name=t -c user.email=t@t commit -qm patched
tip=$(git -C "$seed_src/third_party/src/maux-patched" rev-parse HEAD)
stage_preflight_seed_maux_tree "$seed_dst" "$seed_src" --git
test "$(git -C "$seed_dst/third_party/src/maux-patched" rev-parse HEAD)" = "$tip"
test "$(cat "$seed_dst/third_party/src/maux-patched/build/play.po")" = "patched"
test "$(cat "$seed_dst/third_party/src/maux/file.c")" = "pristine"
# worktree gitfile + gitdir pointers must stay inside the destination
# (the clone's origin URL in .git/config legitimately names the source)
! grep -q "$seed_src" "$seed_dst/third_party/src/maux-patched/.git"
if [ -d "$seed_dst/third_party/src/maux/.git/worktrees" ]; then
    ! grep -rq "$seed_src" "$seed_dst/third_party/src/maux/.git/worktrees"
fi
rm -rf "$seed_src" "$seed_dst"
echo "clean-seed helper (--git mode): PASS"

echo "== wpuasm self-test + built-in parity + round-trip (A2-1574) =="
python3 -I -B tools/wpuasm.py --self-test
wasm_tmp=$(mktemp -d)
cat > "$wasm_tmp/sum.wpuasm" <<'EOF'
.module_id 0xA250
.mem_ceiling 4096
.stack_ceiling 8
.fuel 100000
.caps reduce+input_len
.import REDUCE_SUM reduce
.import INPUT_LEN input_len
    push 0
    call_host INPUT_LEN
    call_host REDUCE_SUM
    ret
EOF
cat > "$wasm_tmp/xor.wpuasm" <<'EOF'
.module_id 0xA251
.mem_ceiling 4096
.stack_ceiling 8
.fuel 100000
.caps xor_fold+input_len
.import XOR_FOLD xor_fold
.import INPUT_LEN input_len
    push 0
    call_host INPUT_LEN
    call_host XOR_FOLD
    ret
EOF
cat > "$wasm_tmp/loop.wpuasm" <<'EOF'
.module_id 0x42
start:
    push 1
    jnz start
    jmp done
    nop
done:
    ret
EOF
python3 -I -B tools/wpuasm.py asm "$wasm_tmp/sum.wpuasm" -o "$wasm_tmp/sum.wpu"
python3 -I -B tools/wpuasm.py asm "$wasm_tmp/xor.wpuasm" -o "$wasm_tmp/xor.wpu"
python3 -I -B tools/wpuasm.py asm "$wasm_tmp/loop.wpuasm" -o "$wasm_tmp/loop.wpu"
# C-core built-in images dumped by the loopback binary must match byte-for-byte
mkdir -p "$wasm_tmp/dump"
WPUCTL_DUMP_BUILTIN_DIR="$wasm_tmp/dump" \
    firmware/wpu-rp2350/build/test_wpuctl_loopback_plain \
    firmware/wpu-rp2350/build/workloads >/dev/null
cmp "$wasm_tmp/dump/sum.wpu" "$wasm_tmp/sum.wpu"
cmp "$wasm_tmp/dump/xor.wpu" "$wasm_tmp/xor.wpu"
# asm -> dis -> asm round-trip byte-identical; malformed dis fails nonzero
python3 -I -B tools/wpuasm.py dis "$wasm_tmp/loop.wpu" -o "$wasm_tmp/loop2.wpuasm"
python3 -I -B tools/wpuasm.py asm "$wasm_tmp/loop2.wpuasm" -o "$wasm_tmp/loop2.wpu"
cmp "$wasm_tmp/loop.wpu" "$wasm_tmp/loop2.wpu"
printf 'tiny' > "$wasm_tmp/bad.wpu"
if python3 -I -B tools/wpuasm.py dis "$wasm_tmp/bad.wpu" >/dev/null 2>&1; then
    echo "wpuasm: malformed image was accepted" >&2; exit 1
fi
rm -rf "$wasm_tmp"
echo "wpuasm parity/round-trip: PASS"

echo "== wpuasm workload modules (A2-1586) =="
wl_tmp=$(mktemp -d)
for w in firmware/wpu-runtime/workloads/*.wpuasm; do
    n=$(basename "$w" .wpuasm)
    python3 -I -B tools/wpuasm.py asm "$w" -o "$wl_tmp/$n.wpu"
    python3 -I -B tools/wpuasm.py dis "$wl_tmp/$n.wpu" -o "$wl_tmp/$n.wpuasm"
    python3 -I -B tools/wpuasm.py asm "$wl_tmp/$n.wpuasm" -o "$wl_tmp/$n.round.wpu"
    cmp "$wl_tmp/$n.wpu" "$wl_tmp/$n.round.wpu"
done
rm -rf "$wl_tmp"
echo "wpuasm workloads: PASS ($(ls firmware/wpu-runtime/workloads/*.wpuasm | wc -l | tr -d ' ') modules)"

echo "== build-direct-minix-image.sh bash guard (A2-1574) =="
guard_out=$(mktemp)
if sh scripts/build-direct-minix-image.sh >"$guard_out" 2>&1; then
    echo "bash guard: sh invocation unexpectedly succeeded" >&2; exit 1
fi
grep -q "bash scripts/build-direct-minix-image.sh" "$guard_out"
rm -f "$guard_out"
echo "bash guard: PASS"

echo "== A2-1870: host-pipe module exec + fail-closed silent card =="
# The host_trace_device run above already executed wpu-pack modules over the
# pipe with this exact guest binary; assert the crc32 exec result explicitly.
grep -q 'result 3421780262 (0xcbf43926)' "$E2E/harness.log" ||
    fail "wpu-pack crc32 module exec result missing from the pipe e2e"
# A silent card (fds 3/4 closed) must fail closed with a bounded run, not
# spin: the guest transport polls under budget and reports ENODEV.
silent=$(mktemp)
start_ms=$(date +%s%N)
if build/wpuctl-host/wpuctl_host probe 3>"$silent" 4</dev/null >"$silent" 2>&1; then
    cat "$silent"; rm -f "$silent"; fail "probe against a silent card exited 0"
fi
elapsed_ms=$(( ($(date +%s%N) - start_ms) / 1000000 ))
grep -qi 'no WPU card\|timed out\|failed' "$silent" ||
    { cat "$silent"; rm -f "$silent"; fail "silent card: no clean diagnostic"; }
[ "$elapsed_ms" -lt 30000 ] ||
    { rm -f "$silent"; fail "silent card probe took ${elapsed_ms} ms"; }
rm -f "$silent"
echo "host-pipe module exec + fail-closed silent card: PASS (${elapsed_ms} ms)"

echo "test-wpuctl-host: PASS"
