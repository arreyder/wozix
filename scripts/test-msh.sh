#!/usr/bin/env bash
# test-msh.sh -- A2-882: msh TAB completion and its size budget. HOST only.
# The guest binary loads at $0800 and must end by $BE00; what is left under
# the stack is the heap, which check-msh-alloc.py replays a parse load in.
set -euo pipefail
ulimit -c 0  # RLIMIT_CORE=0 (A2-2322): no core dumps from mandatory host gates
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
export PYTHONDONTWRITEBYTECODE=1
echo "== msh: TAB completion (host) =="
python3 -I -B scripts/test-msh-tab.py
echo "== msh: size budget =="
. "$ROOT/scripts/lib/skip-guard.sh"
if [ ! -x toolchains/.install/llvm-mos-repaired/bin/mos-common-clang ]; then
    skip_or_fail "test-msh: size budget (no LLVM-MOS)"
fi
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
make -s -j"$(stage_jobs)" "$ROOT/build/bin/maux-llvm/msh.bin"
size=$(stat -c %s build/bin/maux-llvm/msh.bin)
max=$((0xBE00 - 0x0800))
echo "  msh.bin $size B of $max, $((max - size)) B free"
[ "$size" -le "$max" ] || { echo "test-msh: too big"; exit 1; }
python3 -I -B scripts/check-msh-alloc.py
echo "test-msh: PASS"
