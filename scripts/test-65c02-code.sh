#!/bin/sh
# Build and audit the representative emitted W65C02S artifact set.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. scripts/lib/stage-preflight.sh
stage_preflight_env "$ROOT"
case $#:$* in
    0:) scripts/build-direct-minix-image.sh ;;
    1:--built) ;;  # test-direct-minix.sh already rebuilt these exact inputs
    *) echo "usage: $0 [--built]" >&2; exit 2 ;;
esac
python3 -W error -B -m unittest discover -s scripts -p 'test_check_65c02_code.py'
stage_make bin/maux/cbank.bin "$ROOT/build/bin/maux-llvm/cbank.bin" \
    "$ROOT/build/bin/maux/chello.bin" "$ROOT/build/bin/maux-llvm/chello.bin" \
    "$ROOT/build/bin/maux-llvm/msh.bin"
scripts/build-direct-drivers.sh build/65c02-code/drivers
python3 -I -B scripts/check-65c02-code.py scripts/65c02-code-baseline.json \
    --driver-dir build/65c02-code/drivers
