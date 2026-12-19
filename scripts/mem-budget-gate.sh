#!/usr/bin/env bash
# Reproducible memory-budget regression check (host-only static ledger + ZX02;
# optional --emu flag runs RAMWorks exhaustion + A2_MEMWATCH stack checks).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

KDIR="${MAUX_KERNEL_DIR:-}"
KARGS=()
if [[ -n "$KDIR" ]]; then
    KARGS=(--kernel-dir "$KDIR")
fi

python3 scripts/mem-ledger.py \
    --root "$ROOT" "${KARGS[@]}" --zx02 \
    --json build/reports/mem-ledger.json \
    --markdown build/reports/mem-ledger.md \
    --check-budget tests/memory/budget-baseline.json

if [[ "${1:-}" == "--emu" ]]; then
    scripts/test-mem-exhaust.sh "16 32 64"
fi
