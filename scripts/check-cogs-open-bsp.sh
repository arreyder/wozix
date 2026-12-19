#!/usr/bin/env bash
# A2-1900: HOST + CROSS-BUILD gate for the clean-slate open CoGS target.
#
#   scripts/check-cogs-open-bsp.sh
#
# Runs, in order:
#   1. the continuity compile-time guard (defining the record without a
#      metered pin map must fail with NEEDS-PHYSICAL-CONTINUITY-CHECK) and
#      the positive placeholder compile;
#   2. the full wpu-rp2350 host suite (plain + ASan/UBSan) twice, checking
#      the two runs report identical suite summaries;
#   3. the WPU-PICO-SKIP contract with PICO_SDK_PATH unset (pico rc=0 with
#      the token, pico-check non-zero with the token);
#   4. scripts/check-wpu-cross.sh: cortex-m33 crosscheck, the real Pico SDK
#      build of BOTH firmwares, and the linked-ELF stack gates for the
#      reference and cogs-open images;
#   5. cogs-open ELF .text/.data/.bss and .uf2 size/sha256 evidence.
#
# With PICO_SDK_PATH unset step 4 still runs the crosscheck and prints
# WPU-ELF-STACK-SKIP (never a silent pass); export
# PICO_SDK_PATH=~/wozix/tools/pico-sdk-2.1.1
# for the .uf2 + stack gate.  HOST/CROSS-BUILD only: nothing is flashed.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
FW="$ROOT/firmware/wpu-rp2350"
CROSS_SDK_OUT="$ROOT/build/a21875-cross/pico-elf/pico"
OUT="$ROOT/build/a21900-cogs-open"

pass=0; fail=0
note() { # rc description
    if [ "$1" = 0 ]; then pass=$((pass+1)); echo "ok   $2";
    else fail=$((fail+1)); echo "FAIL $2"; fi
}

mkdir -p "$OUT" "$ROOT/build"

# --- 1) continuity compile-time guard ------------------------------------
if cc -std=c11 -I"$FW/include" -DWPU_COGS_OPEN_CONTINUITY_RECORD=1 \
      -c "$FW/src/wpu_board_cogs_open.c" -o "$OUT/guard.o" \
      >"$OUT/guard.out" 2>"$OUT/guard.err"; then
    note 1 "continuity record without a metered map must fail the build"
else
    grep -q "NEEDS-PHYSICAL-CONTINUITY-CHECK" "$OUT/guard.err"
    note $? "guard fires with the NEEDS-PHYSICAL-CONTINUITY-CHECK token"
fi
cc -std=c11 -I"$FW/include" -c "$FW/src/wpu_board_cogs_open.c" \
    -o "$OUT/board.o" 2>"$OUT/board.err"
note $? "placeholder board compiles without the record"

# --- 2) host suite (plain + ASan/UBSan) twice, identical summaries -------
make -C "$FW" test >"$OUT/host1.log" 2>&1
note $? "host suite run 1 (plain + ASan/UBSan)"
make -C "$FW" test >"$OUT/host2.log" 2>&1
note $? "host suite run 2 (plain + ASan/UBSan)"
grep -ohE '[a-z0-9_-]+: [0-9]+ checks, [0-9]+ failures.*' \
    "$OUT/host1.log" | sort >"$OUT/host1.tests"
grep -ohE '[a-z0-9_-]+: [0-9]+ checks, [0-9]+ failures.*' \
    "$OUT/host2.log" | sort >"$OUT/host2.tests"
cmp -s "$OUT/host1.tests" "$OUT/host2.tests"
note $? "two host runs report identical suite summaries"
echo "host suites: $(grep -c . "$OUT/host1.tests") summary lines per run"
grep -E "w5500|gpio_safe" "$OUT/host1.tests" | sed 's/^/     /'

# --- 3) WPU-PICO-SKIP contract without the SDK ---------------------------
out=$(env -u PICO_SDK_PATH make -C "$FW" pico PICO_SDK_PATH= 2>&1); rc=$?
case "$out" in *WPU-PICO-SKIP*) tok=0;; *) tok=1;; esac
note $((rc == 0 && tok == 0 ? 0 : 1)) "make pico: WPU-PICO-SKIP rc=0 without the SDK"
out=$(env -u PICO_SDK_PATH make -C "$FW" pico-check PICO_SDK_PATH= 2>&1); rc=$?
case "$out" in *WPU-PICO-SKIP*) tok=0;; *) tok=1;; esac
note $((rc != 0 && tok == 0 ? 0 : 1)) "make pico-check: WPU-PICO-SKIP non-zero without the SDK"

# --- 4)+5) crosscheck, SDK build, stack gates, sizes ---------------------
CMAKE_BUILD_PARALLEL_LEVEL=${CMAKE_BUILD_PARALLEL_LEVEL:-12} \
    bash "$ROOT/scripts/check-wpu-cross.sh" >"$OUT/cross.log" 2>&1
note $? "check-wpu-cross.sh (crosscheck + SDK ELFs + stack gates)"
grep -E "^crosscheck sizes:|elf-stack|check-wpu-cross: PASS" "$OUT/cross.log" | \
    sed 's/^/     /'

if [ -n "${PICO_SDK_PATH:-}" ]; then
    grep -q "cogs-open ELF stack" "$OUT/cross.log"
    note $? "cogs-open linked-ELF a2stack gate ran"
    CELF="$CROSS_SDK_OUT/wpu-rp2350-cogs-open-firmware.elf"
    CUF2="$CROSS_SDK_OUT/wpu-rp2350-cogs-open-firmware.uf2"
    [ -s "$CELF" ] && [ -s "$CUF2" ]
    note $? "cogs-open .elf + .uf2 present"
    if [ -s "$CELF" ]; then
        arm-none-eabi-size "$CELF" >"$OUT/cogs-open.size"
        arm-none-eabi-size -A "$CELF" >"$OUT/cogs-open.sizes"
        TEXT=$(awk '$1==".text"||/^\.text\./{t+=$2} END{print t+0}' "$OUT/cogs-open.sizes")
        ROD=$(awk '$1==".rodata"||/^\.rodata\./{t+=$2} END{print t+0}' "$OUT/cogs-open.sizes")
        DATA=$(awk '$1==".data"||/^\.data\./{t+=$2} END{print t+0}' "$OUT/cogs-open.sizes")
        BSS=$(awk '$1==".bss"||/^\.bss\./{t+=$2} END{print t+0}' "$OUT/cogs-open.sizes")
        echo "     cogs-open ELF: .text=$TEXT .rodata=$ROD .data=$DATA .bss=$BSS (sum=$((TEXT+ROD+DATA+BSS)) B)"
        note $((TEXT > 0 && BSS > 0 ? 0 : 1)) "cogs-open .text/.bss parsed from the linked ELF"
        if [ -s "$CUF2" ]; then
            echo "     cogs-open UF2: $(stat -c%s "$CUF2") B sha256=$(sha256sum "$CUF2" | awk '{print $1}')"
        fi
    fi
else
    echo "WPU-COGS-OPEN-SKIP: PICO_SDK_PATH unset; the .uf2 + stack gate need the SDK"
fi

echo "check-cogs-open-bsp: PASS=$pass FAIL=$fail"
[ "$fail" = 0 ]
