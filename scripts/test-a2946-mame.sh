#!/usr/bin/env bash
# A2-946: bounded /dev/ttya0 RX diagnostic on the promoted a2-934 workstation
# card (sha256 ab4f1606...).  Follows A2-943, which failed both --slip and
# --ppp with the runner's own A2_SSC_IRQ=on posture; scripts/play-maux.sh
# boots every session with the SSC Interrupts jumper Off, so this wrapper runs
# with it unset (matching the launcher) unless --irq-on asks otherwise.
#
# scripts/test-net-a2917-mame.sh is the per-mode runner.  This wrapper pins the
# card, swaps in the A2-946 diagnostic guest scripts + scorecard, keeps MAME's
# own stdout (the CMD/OVRN/RD SSC taps), and adds the acceptance evidence:
#   * the promoted card is byte-identical before and after;
#   * exactly one boot banner (rising edge) per mode;
#   * fsck.minix -f, a2minix fsck and block 0 on each post-run scratch copy;
#   * 0 leftover lab containers.
#
# usage: test-a2946-mame.sh [--stage-only] [--check-only] [--slip|--ppp]
#                           [--irq-on] [--debug <0|1|2|3>]
#   --stage-only  host preflight only (0 MAME boots)
#   --check-only  re-score the retained runs (boot count, fsck, checker; 0 boots)
#   --slip|--ppp  qualify only one mode (default: ppp then slip; 2 boots)
#   --irq-on      set the SSC Interrupts jumper on (A2_SSC_IRQ=on)
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

PIN=ab4f16062f5c4a66962c0efd2ec77d54d6dc9d90d9d157b7afaadd129279d23f
CARD="$ROOT/build/disks/maux-direct-workstation.hdv"
RUNNER="$ROOT/scripts/test-net-a2917-mame.sh"
NETDIR="$ROOT/build/a2917-mame"
OUT="$ROOT/build/a2946-mame"
CHECK="$ROOT/scripts/check-a2946-captures.py"

STAGE=0; CHECKONLY=0; ONLY=""; FAILED=0
export A2_SSC_IRQ="${A2_SSC_IRQ:-}"
export A2_SSC_FLOW="${A2_SSC_FLOW:-2:rts}"
export A2_DEBUG_SSC="${A2_DEBUG_SSC:-3}"
export A2917_WALL_CAP="${A2917_WALL_CAP:-720}"
export A2917_CHECK="$CHECK"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --stage-only) STAGE=1 ;;
        --check-only) CHECKONLY=1 ;;
        --slip) ONLY=slip ;;
        --ppp) ONLY=ppp ;;
        --irq-on) export A2_SSC_IRQ=on ;;
        --flow) export A2_SSC_FLOW="$2"; shift ;;
        --debug) export A2_DEBUG_SSC="$2"; shift ;;
        -h|--help) sed -n '2,26p' "$0"; exit 0 ;;
        *) echo "test-a2946-mame: unknown argument '$1'" >&2; exit 2 ;;
    esac
    shift
done
MODES=(ppp slip)
[[ -n $ONLY ]] && MODES=("$ONLY")
say() { printf '%s\n' "$@"; }
mkdir -p "$OUT"

A2M="$ROOT/build/tools/a2minix"
[[ -x $A2M ]] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" \
    go build -o "$A2M" ./cmd/a2minix

sha_of() { sha256sum "$1" | cut -d' ' -f1; }
run_dir() { printf '%s/run-a2946-%s' "$NETDIR" "$1"; }
guest_for() {  # $1 = mode
    if [[ $1 == slip ]]; then printf '%s/scripts/net-a2946-slip.msh' "$ROOT"
    else printf '%s/scripts/net-a2946.msh' "$ROOT"; fi
}

# --------------------------------------------------------------- preflight
say "== A2-946: SSC Interrupts jumper '${A2_SSC_IRQ:-off}', flow '$A2_SSC_FLOW', A2_DEBUG_SSC=$A2_DEBUG_SSC =="
if (( ! CHECKONLY )); then
    got=$(sha_of "$CARD")
    [[ $got == "$PIN" ]] || { echo "test-a2946-mame: card sha $got != pin $PIN" >&2; exit 1; }
    [[ -f $OUT/card-prestage.hdv ]] || cp "$CARD" "$OUT/card-prestage.hdv"
    printf '%s\n' "$PIN" >"$OUT/pin.txt"
    say "== preflight: runner --stage-only (0 MAME boots) =="
    for m in "${MODES[@]}"; do
        if ! A2917_GUEST=$(guest_for "$m") A2917_DIRTAG="a2946-$m" \
             "$RUNNER" --stage-only --"$m" >"$OUT/stage-$m.log" 2>&1; then
            tail -6 "$OUT/stage-$m.log" >&2
            echo "test-a2946-mame: stage failed for $m" >&2
            exit 1
        fi
        tail -1 "$OUT/stage-$m.log"
    done
fi
if (( STAGE )); then
    say "test-a2946-mame: --stage-only PASS (0 MAME boots)"
    exit 0
fi

boot_count() {  # $1 = run dir
    local dir="$1" prev=0 boots=0 f b
    for f in "$dir"/snaps/*.txt; do
        [[ -e $f ]] || continue
        b=0
        grep -q 'loading /boot/maux' "$f" && b=1
        if [[ $b = 1 && $prev = 0 ]]; then boots=$((boots + 1)); fi
        prev=$b
    done
    printf '%s' "$boots"
}

count_captures() {  # $1 = run dir
    local n=0 f
    for f in "$1"/snaps/*.txt; do [[ -e $f ]] && n=$((n + 1)); done
    printf '%s' "$n"
}

# --------------------------------------------------------------- post-run
postrun() {  # $1 = mode
    local m="$1" dir card="$OUT/card-post-$m.hdv" out="$OUT/postrun-$m.txt"
    dir=$(run_dir "$m")
    [[ -d $dir ]] || { say "  FAIL: no run dir $dir (the $m run never started)"; FAILED=1; return 0; }
    [[ -f $card ]] || cp "$NETDIR/card.hdv" "$card"
    [[ -f $OUT/slipd-$m.log ]] || cp "$NETDIR/slipd.log" "$OUT/slipd-$m.log"
    local boots rc b0 b1 now
    boots=$(boot_count "$dir")
    : >"$out"
    printf 'boots=%s\n' "$boots" >>"$out"
    set +e
    fsck.minix -f "$card" >"$OUT/fsck-minix-$m.log" 2>&1; rc=$?
    set -e
    printf 'fsck.minix rc %s\n' "$rc" >>"$out"
    set +e
    "$A2M" fsck "$card" >"$OUT/a2minix-fsck-$m.log" 2>&1; rc=$?
    set -e
    printf 'a2minix fsck rc %s\n' "$rc" >>"$out"
    b0=$(dd if="$OUT/card-prestage.hdv" bs=512 count=1 status=none | sha256sum | cut -d' ' -f1)
    b1=$(dd if="$card" bs=512 count=1 status=none | sha256sum | cut -d' ' -f1)
    if [[ $b0 = "$b1" ]]; then echo "block0 identical" >>"$out"; else echo "block0 CHANGED" >>"$out"; fi
    now=$(sha_of "$CARD")
    if [[ $now = "$PIN" ]]; then echo "promoted image identical" >>"$out"; else echo "promoted image CHANGED" >>"$out"; fi
    say "  $m: boots=$boots $(grep -v '^boots=' "$out" | tr '\n' ' ')"
    say "  $m: post-run card sha $(sha_of "$card")"
}

# ------------------------------------------------------------------ a run
run_mode() {  # $1 = mode
    local m="$1" dir rc t0 t1
    dir=$(run_dir "$m")
    say "== run: --$m (1 MAME boot, jumper '${A2_SSC_IRQ:-off}') =="
    rm -f "$OUT/card-post-$m.hdv" "$OUT/slipd-$m.log"
    t0=$(date +%s)
    set +e
    A2917_GUEST=$(guest_for "$m") A2917_DIRTAG="a2946-$m" "$RUNNER" --"$m" >"$OUT/runner-$m.log" 2>&1
    rc=$?
    set -e
    t1=$(date +%s)
    say "  runner --$m exit $rc in $((t1 - t0)) s; $(count_captures "$dir") captures"
    [[ $rc = 0 ]] || { say "  FAIL: the $m scorecard exited $rc"; FAILED=1; }
    tail -3 "$OUT/runner-$m.log" | sed 's/^/  runner: /'
    postrun "$m"
}

# -------------------------------------------------------------- acceptance
final() {
    say "== acceptance =="
    local m b total=0 left
    for m in "${MODES[@]}"; do
        b=$(boot_count "$(run_dir "$m")")
        total=$((total + b))
        if [[ $b != 1 ]]; then say "  FAIL: $m boots=$b (need exactly 1)"; FAILED=1; else say "  ok: $m boots=1"; fi
        grep -q 'fsck.minix rc 0' "$OUT/postrun-$m.txt" || { say "  FAIL: $m fsck.minix"; FAILED=1; }
        grep -q 'a2minix fsck rc 0' "$OUT/postrun-$m.txt" || { say "  FAIL: $m a2minix fsck"; FAILED=1; }
        grep -q 'block0 identical' "$OUT/postrun-$m.txt" || { say "  FAIL: $m block 0"; FAILED=1; }
        grep -q 'promoted image identical' "$OUT/postrun-$m.txt" || { say "  FAIL: $m promoted card changed"; FAILED=1; }
    done
    left=$(emu_container_left)
    say "  containers left: $left"
    [[ $left = 0 ]] || FAILED=1
    say "== MAME boots: $total (target 2, budget 3) =="
    # A2-957: return the verdict.  `final | tee` runs this in a subshell, so
    # FAILED could not reach the caller and the wrapper exited 0 on a FAIL;
    # the caller reads PIPESTATUS[0].
    if [[ $FAILED = 0 ]]; then say "test-a2946-mame: PASS"; return 0
    else say "test-a2946-mame: FAIL"; return 1; fi
}

if (( CHECKONLY )); then
    say "== check-only: re-scoring the retained runs (0 MAME boots) =="
    for m in "${MODES[@]}"; do
        [[ -f $OUT/slipd-$m.log ]] && cp "$OUT/slipd-$m.log" "$NETDIR/slipd.log"
        postrun "$m"
        if [[ -d $NETDIR/run-a2946-$m ]]; then
            set +e
            python3 "$CHECK" "$NETDIR/run-a2946-$m" "$NETDIR" "$m" | tee "$NETDIR/run-a2946-$m/scorecard.txt"
            [[ ${PIPESTATUS[0]} = 0 ]] || FAILED=1
            set -e
        fi
    done
    final | tee "$OUT/summary.txt"
    exit "${PIPESTATUS[0]}"
fi

for m in "${MODES[@]}"; do run_mode "$m"; done
final | tee "$OUT/summary.txt"
exit "${PIPESTATUS[0]}"
