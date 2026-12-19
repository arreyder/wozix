#!/usr/bin/env bash
# A2-1865 (GH16/#17): RP2350 cross-compilation gate.
#
# Compiles every hardware-independent WPU firmware object (wpu-rp2350 core +
# trace service + MMIO window + firmware glue + wpu-runtime verifier/VM/
# bridge) with arm-none-eabi-gcc for -mcpu=cortex-m33 -mthumb -Os under the
# host-strict warning set, partial-links them, and reports the exact
# .text/.rodata/.bss footprint.  The full Pico SDK / .uf2 link is NOT part
# of this gate: without PICO_SDK_PATH the `pico` target must print the
# explicit WPU-PICO-SKIP verdict (rc 0) and `pico-check` must fail (rc 1).
#
# Usage: scripts/check-wpu-cross.sh [--quiet]
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build/a21865-cross"
FW="$ROOT/firmware/wpu-rp2350"
LOG="$OUT/crosscheck.log"
QUIET=0
[ "${1:-}" = "--quiet" ] && QUIET=1

pass=0; fail=0
note() { # rc description
    if [ "$1" = 0 ]; then pass=$((pass+1)); [ "$QUIET" = 1 ] || echo "ok   $2";
    else fail=$((fail+1)); echo "FAIL $2"; fi
}

command -v arm-none-eabi-gcc >/dev/null 2>&1
note $? "arm-none-eabi-gcc on PATH"
command -v cmake >/dev/null 2>&1
note $? "cmake on PATH"

mkdir -p "$OUT"
rm -rf "$OUT/fw"
make -C "$FW" crosscheck BUILD="$OUT/fw" >"$LOG" 2>&1
rc=$?
note $([ $rc -eq 0 ] && echo 0 || echo 1) "make crosscheck rc=$rc"

n_objs=$(sed -n 's/^crosscheck: \([0-9][0-9]*\) objects compiled, 0 warnings.*/\1/p' "$LOG" | tail -1)
[ -n "$n_objs" ]
note $? "crosscheck reports an object count"
grep -q 'crosscheck: [0-9][0-9]* objects compiled, 0 warnings' "$LOG"
note $? "$n_objs objects compiled with 0 warnings (-mcpu=cortex-m33 -mthumb -Os)"
grep -q -- '-mcpu=cortex-m33 -mthumb -Os' "$LOG"
note $? "cross flags are Cortex-M33 Thumb -Os"

SIZES="$OUT/fw/cross/sizes.txt"
[ -s "$SIZES" ]
note $? "partial-linked object sizes.txt present"

if [ -n "${PICO_SDK_PATH:-}" ]; then
    grep -q 'PICO_SDK_PATH set' "$LOG"
    note $? "SDK present: crosscheck points at 'make pico'"
else
    grep -q 'WPU-PICO-SKIP: full .uf2 link not qualified' "$LOG"
    note $? "no SDK: explicit WPU-PICO-SKIP .uf2 verdict"
fi

# Exact footprint: sum every .text*/.rodata*/.bss* section of the relocatable
# link (function/data sections are on, so the sums are the real code/model
# split).
read -r T R B TOT < <(python3 - "$SIZES" <<'PY'
import re, sys
t = r = b = 0
for line in open(sys.argv[1]):
    m = re.match(r'^(\.[A-Za-z0-9_.]+)\s+(\d+)\s', line)
    if not m:
        continue
    name, size = m.group(1), int(m.group(2))
    if name.startswith('.text'):
        t += size
    elif name.startswith('.rodata'):
        r += size
    elif name.startswith('.bss'):
        b += size
print(t, r, b, t + r + b)
PY
)
note $([ "$TOT" -gt 0 ] && echo 0 || echo 1) "footprint parsed"
echo "crosscheck sizes: .text=$T .rodata=$R .bss=$B (sum=$TOT B)"

# The SDK SKIP contract: pico stays green without the SDK, pico-check fails.
out=$(env -u PICO_SDK_PATH make -C "$FW" pico PICO_SDK_PATH= 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *WPU-PICO-SKIP*) true;; *) false;; esac; }
note $? "make pico: WPU-PICO-SKIP and rc=0 without the SDK"
out=$(env -u PICO_SDK_PATH make -C "$FW" pico-check PICO_SDK_PATH= 2>&1); rc=$?
{ [ $rc -ne 0 ] && case "$out" in *WPU-PICO-SKIP*) true;; *) false;; esac; }
note $? "make pico-check: WPU-PICO-SKIP and non-zero without the SDK"

echo "check-wpu-cross: PASS=$pass FAIL=$fail"
[ "$fail" = 0 ]
