#!/bin/sh
# Build and audit the representative emitted W65C02S artifact set.
#
# --built skips the direct-minix image rebuild (test-direct-minix.sh already
# built these exact inputs). It is not read-only: the gate still stages
# build/bin/maux/* and (re)builds the three drivers into
# build/65c02-code/drivers/ before auditing them.
set -eu
ulimit -c 0  # RLIMIT_CORE=0 (A2-2322): no core dumps from mandatory host gates
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. scripts/lib/stage-preflight.sh
stage_preflight_env "$ROOT"
stage_preflight_direct_image_hint "$ROOT"
case $#:$* in
    0:) scripts/build-direct-minix-image.sh ;;
    1:--built) ;;  # skip the image rebuild; still stages build/bin/maux/* and build/65c02-code/drivers/
    *) echo "usage: $0 [--built]  (--built: skip the direct-minix image rebuild; still stages build/bin/maux/* and builds the drivers into build/65c02-code/drivers/)" >&2; exit 2 ;;
esac
python3 -W error -B -m unittest discover -s scripts -p 'test_check_65c02_code.py'
# A2-1744: no guest tool may call the libc fopen() (it needs heap the
# process may not have; A2-1740 found service/jq dead on the card).
python3 -I -B scripts/check-guest-fopen.py || { echo "65C02 code gate: guest fopen audit FAILED" >&2; exit 1; }
stage_make bin/maux/cbank.bin "$ROOT/build/bin/maux-llvm/cbank.bin" \
    "$ROOT/build/bin/maux/chello.bin" "$ROOT/build/bin/maux-llvm/chello.bin" \
    "$ROOT/build/bin/maux-llvm/msh.bin"
scripts/build-direct-drivers.sh build/65c02-code/drivers
python3 -I -B scripts/check-65c02-code.py scripts/65c02-code-baseline.json \
    --driver-dir build/65c02-code/drivers
