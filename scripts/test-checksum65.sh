#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
L="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
mkdir -p build/checksum65-test
"$L/mos-sim-clang" -mcpu=mos65c02 -Os -fno-lto os/maux/netd/checksum65_test.c os/maux/netd/checksum65.s sdk/maux/llvm-mos/crc16.s -o build/checksum65-test/test
mos-sim --cmos build/checksum65-test/test
