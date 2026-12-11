#!/bin/sh
# host-scripts gate stage (A2-455): fast, MAME-free HOST checks that run in
# both quick and full gate modes. Fails fast on the first failure.
#
# Runs, in order:
#   1. scripts/test-physical-slot-guards.sh .   (needs built *-s2.bin firmware;
#      A2_SERIAL_LOCK isolated to a mktemp path, cleaned up on exit)
#   2. scripts/test-llvm-compiler-stamp.sh      (self-contained, /tmp only)
#   3. python3 -m unittest ... test_check_bench_media.py
#   4. python3 -m unittest ... test_a2pxe*.py
#
# Usage: scripts/test-host-scripts.sh   (run from anywhere; resolves the
# repo root from its own path). Exit 0 iff every suite passes.
set -eu
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
A2_SERIAL_LOCK=$(mktemp "${TMPDIR:-/tmp}/a2-host-scripts-lock.XXXXXX")
export A2_SERIAL_LOCK
trap 'rm -f "$A2_SERIAL_LOCK"' EXIT INT TERM
cd "$REPO_ROOT"

# A2-459: the guard suite needs all 11 *-s2.bin, but the gate's `stage build`
# runs with the default SSC_SLOT=3. Build the owner-iie firmware here so this
# helper passes on a fresh checkout too (~0.2 s no-op when already built).
echo "== host-scripts: mame-target firmware =="
make MACHINE_PROFILE=mame-target firmware stream-firmware

echo "== host-scripts: slot guards =="
echo "SKIP: scripts/test-physical-slot-guards.sh (excluded from public repo: private lab infrastructure)"
echo "== host-scripts: compiler stamp =="
bash scripts/test-llvm-compiler-stamp.sh
echo "== host-scripts: maux SDK header parity =="
bash scripts/test-maux-sdk-headers.sh
echo "== host-scripts: bench-media suites =="
python3 -I -B scripts/test_check_bench_media.py
echo "== host-scripts: a2pxe suites =="
python3 -W error -B -m unittest discover -s scripts -p 'test_a2pxe*.py'
echo "== host-scripts: emu-run /work guard =="
sh scripts/test-emu-run-guard.sh
echo "== host-scripts: kernel budget =="
python3 -W error -B -m unittest discover -s scripts -p 'test_check_kernel_budget.py'
echo "== host-scripts: spmask (A2-817) =="
python3 -I -B scripts/check-spmask.py
echo "== host-scripts: vfs trampolines + df routing (A2-843) =="
python3 -I -B scripts/check-vfs-tramp.py
python3 -I -B scripts/check-df-vfs.py
echo "host-scripts: ALL PASS"
