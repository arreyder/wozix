#!/bin/sh
# A2-1567: HOST loopback suite for /bin/wpuctl.
# Runs the wpuctl core against wpu_rp2350_bridge + wpu-runtime (plain and
# ASan/UBSan via the firmware Makefile), the existing test_wpu /
# wpu-runtime / wpu-bridge suites, and the guest binary's -h/--help
# exit-0 contract (host-compiled; help returns before any slot access).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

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

echo "== wpuctl trace e2e: real CLI -> WSP -> a2trace verify =="
rm -rf build/wpuctl-host/trace-e2e
mkdir -p build/wpuctl-host/trace-e2e
firmware/wpu-rp2350/build/host_trace_device build/wpuctl-host/wpuctl_host \
    build/wpuctl-host/trace-e2e
cmp build/wpuctl-host/trace-e2e/drained.a2tr \
    build/wpuctl-host/trace-e2e/expected.a2tr
firmware/wpu-fpga/build/a2trace verify \
    build/wpuctl-host/trace-e2e/drained.a2tr
firmware/wpu-fpga/build/a2trace info \
    build/wpuctl-host/trace-e2e/drained.a2tr > build/wpuctl-host/drained.info
grep -q '^verdict=ok framing=ok$' build/wpuctl-host/drained.info
grep -q 'irq_to_rti=valid' build/wpuctl-host/drained.info
grep -q 'rti_fetches=1' build/wpuctl-host/drained.info
echo "wpuctl trace e2e: PASS (drained file verified by a2trace)"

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
.mem_ceiling 256
.stack_ceiling 8
.fuel 1000
.caps reduce
.import REDUCE_SUM reduce
    push 0
    push 256
    call_host REDUCE_SUM
    ret
EOF
cat > "$wasm_tmp/xor.wpuasm" <<'EOF'
.module_id 0xA251
.mem_ceiling 256
.stack_ceiling 8
.fuel 1000
.caps xor_fold
.import XOR_FOLD xor_fold
    push 0
    push 256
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

echo "test-wpuctl-host: PASS"
