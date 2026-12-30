#!/usr/bin/env bash
# A2-1865/A2-1875 (GH16/#17): RP2350 cross-compilation gate.
#
# Compiles every hardware-independent WPU firmware object (wpu-rp2350 core +
# trace service + MMIO window + firmware glue + USB CDC adapter + wpu-runtime
# verifier/VM/bridge) with arm-none-eabi-gcc for
# -mcpu=cortex-m33 -mthumb -Os -fstack-usage under the host-strict warning
# set, partial-links them, and reports:
#   - the object count and warning count (parsed, never hardcoded);
#   - the exact .text/.rodata/.data/.bss footprint;
#   - the worst-case per-function stack usage from the .su files;
#   - the static SRAM budget (sections + CDC rings + bridge slots + arena)
#     against the RP2350's 520 KiB SRAM.
# The full Pico SDK / .uf2 link is NOT part of this gate: without
# PICO_SDK_PATH the `pico` target must print the explicit WPU-PICO-SKIP
# verdict (rc 0) and `pico-check` must fail (rc 1).
#
# Usage: scripts/check-wpu-cross.sh [--quiet]
#
# A2-1973 (P0 non-OS trunk consolidation): the A2-1912/A2-1929 frozen
# `.uf2` digests embed `__DATE__`, so pin SOURCE_DATE_EPOCH
# (2026-12-18T12:00:00Z) unless the caller set one; otherwise every
# build on a later day reports different image digests.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-1797595200}
export SOURCE_DATE_EPOCH
OUT="$ROOT/build/a21875-cross"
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

# --- footprint: .text/.rodata/.data/.bss sums of the relocatable link -----
read -r T R D B TOT < <(python3 - "$SIZES" <<'PY'
import re, sys
t = r = d = b = 0
for line in open(sys.argv[1]):
    m = re.match(r'^(\.[A-Za-z0-9_.]+)\s+(\d+)\s', line)
    if not m:
        continue
    name, size = m.group(1), int(m.group(2))
    if name.startswith('.text'):
        t += size
    elif name.startswith('.rodata'):
        r += size
    elif name.startswith('.data'):
        d += size
    elif name.startswith('.bss'):
        b += size
print(t, r, d, b, t + r + d + b)
PY
)
note $([ "$TOT" -gt 0 ] && echo 0 || echo 1) "footprint parsed"
echo "crosscheck sizes: .text=$T .rodata=$R .data=$D .bss=$B (sum=$TOT B)"

# --- worst-case stack: parse the -fstack-usage reports ---------------------
# Format: <file>:<line>:<col>:<function>\t<bytes>\t<static|dynamic,bounded>
read -r STACK_N STACK_MAX STACK_WORST < <(python3 - "$OUT/fw/cross" <<'PY'
import glob, os, sys
rows = []
for path in sorted(glob.glob(os.path.join(sys.argv[1], '*.su'))):
    for line in open(path, errors='replace'):
        parts = line.rstrip('\n').split('\t')
        if len(parts) != 3 or not parts[1].strip().isdigit():
            continue
        rows.append((int(parts[1]), parts[0].split(':')[-1]))
rows.sort(reverse=True)
if not rows:
    print(0, 0, '-')
else:
    print(len(rows), rows[0][0], '{}={}B'.format(rows[0][1], rows[0][0]))
PY
)
note $([ "$STACK_N" -gt 0 ] && echo 0 || echo 1) "stack usage parsed from $STACK_N functions"
echo "crosscheck stack: worst=$STACK_MAX B ($STACK_WORST)"
if [ "$STACK_MAX" -gt 2048 ]; then
    echo "WARN crosscheck stack: worst=$STACK_MAX B exceeds the Pico SDK default stack; the RP2350 core-0 stack is 4 KiB (SCRATCH_Y, WPU_PICO_STACK_SIZE in pico/CMakeLists.txt); move large scratch to static storage (A2-1877)"
fi

# --- static SRAM budget: sections + CDC rings + bridge slots + arena -------
PROBE_OBJ="$OUT/fw/cross/cross_sizes.o"
arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -Os -std=c11 -Wall -Wextra \
    -Werror -ffunction-sections -fdata-sections \
    -I"$FW/include" -I"$FW/../wpu-runtime/include" \
    -c "$FW/bench/cross_sizes.c" -o "$PROBE_OBJ" 2>"$OUT/probe.log"
note $? "SRAM probe compiles"
read -r SZ_CDC SZ_BRIDGE SZ_PROTO < <(python3 - "$PROBE_OBJ" <<'PY'
import re, subprocess, sys
nm = subprocess.run(['arm-none-eabi-nm', '--print-size', '--defined-only',
                     sys.argv[1]], capture_output=True, text=True).stdout
sizes = {}
for line in nm.splitlines():
    p = line.split()
    if len(p) == 4:
        sizes[p[3]] = int(p[1], 16)
print(sizes.get('wpu_probe_usb_cdc', 0), sizes.get('wpu_probe_bridge', 0),
      sizes.get('wpu_probe_proto', 0))
PY
)
note $([ "$SZ_CDC" -gt 0 ] && [ "$SZ_BRIDGE" -gt 0 ] && echo 0 || echo 1) "probe sizes read"
ARENA=65536 # WPU_MEM_MAX: the firmware's linear-memory arena
STATIC=$((D + B + SZ_CDC + SZ_BRIDGE + ARENA))
SRAM=532480 # RP2350: 520 KiB
echo "crosscheck sram: static=$STATIC B (sections=$((D + B)), cdc=$SZ_CDC, bridge=$SZ_BRIDGE, arena=$ARENA) of $SRAM B; free=$((SRAM - STATIC)) B"
note $([ "$STATIC" -gt 0 ] && [ "$STATIC" -lt "$SRAM" ] && echo 0 || echo 1) "static SRAM fits the RP2350 budget"

# The SDK SKIP contract: pico stays green without the SDK, pico-check fails.
out=$(env -u PICO_SDK_PATH make -C "$FW" pico PICO_SDK_PATH= 2>&1); rc=$?
{ [ $rc -eq 0 ] && case "$out" in *WPU-PICO-SKIP*) true;; *) false;; esac; }
note $? "make pico: WPU-PICO-SKIP and rc=0 without the SDK"
out=$(env -u PICO_SDK_PATH make -C "$FW" pico-check PICO_SDK_PATH= 2>&1); rc=$?
{ [ $rc -ne 0 ] && case "$out" in *WPU-PICO-SKIP*) true;; *) false;; esac; }
note $? "make pico-check: WPU-PICO-SKIP and non-zero without the SDK"

# --- A2-1884/A2-1900: linked-ELF stack gates (need the real Pico SDK) -----
# __StackTop-__StackBottom from each linked firmware ELF must cover the worst
# modeled call chain (tools/a2stack.py over -fcallgraph-info=su .ci files,
# with the registered bridge hook attached at its indirect call site) plus
# WPU_STACK_MARGIN (default 1024 B for IRQ/SDK frames that are not modeled).
# The .ci inputs are scoped to one target's CMakeFiles dir: both firmwares
# link a `main`, so the whole build dir would merge two call graphs (A2-1900).
MARGIN=${WPU_STACK_MARGIN:-1024}
stack_gate() { # elf target-dir label
    local stk worst

    stk=$(arm-none-eabi-nm "$1" 2>/dev/null | awk '
        $3=="__StackTop"{t=strtonum("0x"$1)} $3=="__StackBottom"{b=strtonum("0x"$1)}
        END{if(t&&b) print t-b; else print 0}')
    worst=$(python3 "$ROOT/tools/a2stack.py" \
        --attach wpu_proto_feed.part.0=bridge_hook "$2" -- main \
        2>"$OUT/a2stack-$3.err" | awk '{print $2; exit}')
    echo "crosscheck elf-stack $3: __StackTop-__StackBottom=${stk} B; worst modeled=${worst:-?} B (+margin $MARGIN)"
    [ "$stk" -gt 0 ] && [ -n "$worst" ] && [ "$stk" -ge $((worst + MARGIN)) ]
}
if [ -n "${PICO_SDK_PATH:-}" ]; then
    PB="$OUT/pico-elf"
    rm -rf "$PB"
    CMAKE_BUILD_PARALLEL_LEVEL=${CMAKE_BUILD_PARALLEL_LEVEL:-12} \
        make -C "$FW" pico BUILD="$PB" >"$OUT/pico-elf.log" 2>&1
    note $? "pico ELF build for the stack gates (OFF)"
    stack_gate "$PB/pico/wpu-rp2350-firmware.elf" \
        "$PB/pico/CMakeFiles/wpu-rp2350-firmware.dir" firmware
    note $? "OFF reference ELF stack covers its worst modeled chain + margin ${MARGIN} B"

    # A2-1912: the GH20 predictor target builds from the same consolidated
    # head into its own tree; gate its linked-ELF stack independently
    # (A2-1884/A2-1894).
    PB_ON="$OUT/pico-elf-on"
    rm -rf "$PB_ON"
    CMAKE_BUILD_PARALLEL_LEVEL=${CMAKE_BUILD_PARALLEL_LEVEL:-12} \
        make -C "$FW" pico BUILD="$PB_ON" WPU_GH20_PREDICT=ON \
        >"$OUT/pico-elf-on.log" 2>&1
    note $? "pico ELF build with the GH20 predictor (WPU_GH20_PREDICT=ON)"
    stack_gate "$PB_ON/pico/wpu-rp2350-firmware.elf" \
        "$PB_ON/pico/CMakeFiles/wpu-rp2350-firmware.dir" firmware-on
    note $? "predictor-ON ELF stack covers its worst modeled chain + margin ${MARGIN} B"

    COGS_ELF="$PB/pico/wpu-rp2350-cogs-open-firmware.elf"
    if [ -f "$COGS_ELF" ]; then
        stack_gate "$COGS_ELF" \
            "$PB/pico/CMakeFiles/wpu-rp2350-cogs-open-firmware.dir" cogs-open
        note $? "cogs-open ELF stack covers its worst modeled chain + margin ${MARGIN} B"
    else
        echo "WPU-COGS-OPEN-ELF-SKIP: cogs-open ELF missing (WPU_BUILD_COGS_OPEN=OFF?)"
        note 1 "cogs-open ELF present in the SDK build"
    fi
else
    echo "WPU-ELF-STACK-SKIP: linked-ELF stack gates not run (PICO_SDK_PATH is not set)"
fi

# A2-1912: record the three image digests on the consolidated head (the
# report and the physical-test proposal pin these; nothing is flashed).
if [ -n "${PICO_SDK_PATH:-}" ]; then
    for img in "$OUT/pico-elf/pico/wpu-rp2350-firmware.uf2" \
               "$OUT/pico-elf-on/pico/wpu-rp2350-firmware.uf2" \
               "$OUT/pico-elf/pico/wpu-rp2350-cogs-open-firmware.uf2"; do
        [ -f "$img" ] && echo "crosscheck image: $(sha256sum "$img" | awk '{print $1}')  $(basename "$img")  $(stat -c %s "$img") B  [$(dirname "$img" | sed "s|$OUT/||")]"
    done
fi

echo "check-wpu-cross: PASS=$pass FAIL=$fail"
[ "$fail" = 0 ]
