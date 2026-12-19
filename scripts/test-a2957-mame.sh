#!/usr/bin/env bash
# A2-957: MAME-qualify --slip and --ppp on the a2-952 candidate card
# (sha256 377c054a..., commit a908a77), whose kernel gates SSC RX across
# masked work and whose netd drains at most 128 bytes before polling again.
#
# scripts/test-net-a2917-mame.sh is the per-mode runner (a2slipd is the peer:
# 10.77.0.1 <-> 10.77.0.2, echo=7, daytime=13, HTTP=80, closed-port RST) and
# scripts/check-a2957-captures.py is the scorecard: the A2-917/A2-943
# qualification oracle plus MAME's own OVRN/RD taps and the halt marker.
#
# The source card is READ-ONLY: every mode gets its own scratch copy under
# $OUT, and the wrapper proves the copy carries the pinned kernel by finding
# the pinned MAUXPLAY.SYSTEM's bytes inside /boot/maux.
#
# usage: test-a2957-mame.sh [--stage-only] [--check-only] [--slip|--ppp]
#                           [--card <path>] [--pin <sha256>]
#   --stage-only  host preflight only (0 MAME boots)
#   --check-only  re-score the retained runs (0 boots)
#   --slip|--ppp  qualify only one mode (default: slip then ppp; 2 boots)
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

SRC_CARD="~/wozix/a2-952/build/disks/maux-direct-workstation.hdv"
SRC_TREE="~/wozix/a2-952"
PIN=377c054a309553d112f6ddbfcbdf184fbd0833f5234ddacd45702b15d75b1978
RUNNER="$ROOT/scripts/test-net-a2917-mame.sh"
NETDIR="$ROOT/build/a2917-mame"
OUT="$ROOT/build/a2957-mame"
CHECK="$ROOT/scripts/check-a2957-captures.py"

STAGE=0; CHECKONLY=0; ONLY=""; FAILED=0
export A2_SSC_IRQ="${A2_SSC_IRQ:-}"
export A2_SSC_FLOW="${A2_SSC_FLOW:-2:rts}"
export A2_DEBUG_SSC="${A2_DEBUG_SSC:-3}"
export A2917_WALL_CAP="${A2917_WALL_CAP:-900}"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --stage-only) STAGE=1 ;;
        --check-only) CHECKONLY=1 ;;
        --slip) ONLY=slip ;;
        --ppp) ONLY=ppp ;;
        --card) SRC_CARD="$2"; shift ;;
        --pin) PIN="$2"; shift ;;
        -h|--help) sed -n '2,24p' "$0"; exit 0 ;;
        *) echo "test-a2957-mame: unknown argument '$1'" >&2; exit 2 ;;
    esac
    shift
done
MODES=(slip ppp)
[[ -n $ONLY ]] && MODES=("$ONLY")
say() { printf '%s\n' "$@"; }
mkdir -p "$OUT"

A2M="$ROOT/build/tools/a2minix"
[[ -x $A2M ]] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" \
    go build -o "$A2M" ./cmd/a2minix

sha_of() { sha256sum "$1" | cut -d' ' -f1; }
run_dir() { printf '%s/run-a2957-%s' "$NETDIR" "$1"; }
guest_for() {  # $1 = mode -- the A2-917 qualification scripts, unchanged
    if [[ $1 == slip ]]; then printf '%s/scripts/net-a2917-slip.msh' "$ROOT"
    else printf '%s/scripts/net-a2917.msh' "$ROOT"; fi
}

# --------------------------------------------------------------- preflight
say "== A2-957: a2-952 card $PIN =="
say "== SSC jumper '${A2_SSC_IRQ:-off}', flow '$A2_SSC_FLOW', A2_DEBUG_SSC=$A2_DEBUG_SSC, wall cap ${A2917_WALL_CAP}s =="
if (( ! CHECKONLY )); then
    [[ -f $SRC_CARD ]] || { echo "test-a2957-mame: no card at $SRC_CARD" >&2; exit 1; }
    got=$(sha_of "$SRC_CARD")
    [[ $got == "$PIN" ]] || { echo "test-a2957-mame: source card sha $got != pin $PIN" >&2; exit 1; }
    printf '%s\n' "$PIN" >"$OUT/pin.txt"
    # one scratch copy per mode; the source card is only ever read
    for m in "${MODES[@]}"; do
        [[ -f $OUT/card-$m.hdv ]] || cp "$SRC_CARD" "$OUT/card-$m.hdv"
        c=$(sha_of "$OUT/card-$m.hdv")
        [[ $c == "$PIN" ]] || { echo "test-a2957-mame: scratch card $m sha $c != pin" >&2; exit 1; }
    done
    # the copy carries the pinned kernel: MAUXPLAY.SYSTEM's bytes sit in /boot/maux
    KERNEL="$SRC_TREE/build/direct/maux/build/MAUXPLAY.SYSTEM"
    [[ -f $KERNEL ]] || { echo "test-a2957-mame: no kernel at $KERNEL" >&2; exit 1; }
    python3 -I - "$OUT/card-${MODES[0]}.hdv" "$KERNEL" <<'PY'
import subprocess, sys
card, kern = sys.argv[1], sys.argv[2]
boot = subprocess.run(['build/tools/a2minix', 'cat', card, '/boot/maux'],
                      capture_output=True, check=True).stdout
blob = open(kern, 'rb').read()
at = boot.find(blob)
print(f'  /boot/maux {len(boot)} B, kernel {len(blob)} B embedded at offset {hex(at) if at >= 0 else "NOT FOUND"}')
sys.exit(0 if at >= 0 else 1)
PY
    say "== preflight: runner --stage-only per mode (0 MAME boots) =="
    for m in "${MODES[@]}"; do
        if ! A2917_CARD="$OUT/card-$m.hdv" A2917_GUEST=$(guest_for "$m") A2917_DIRTAG="a2957-$m" \
             "$RUNNER" --stage-only --"$m" >"$OUT/stage-$m.log" 2>&1; then
            tail -6 "$OUT/stage-$m.log" >&2
            echo "test-a2957-mame: stage failed for $m" >&2
            exit 1
        fi
        tail -1 "$OUT/stage-$m.log"
    done
fi
if (( STAGE )); then
    say "test-a2957-mame: --stage-only PASS (0 MAME boots)"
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
    b0=$(dd if="$OUT/card-$m.hdv" bs=512 count=1 status=none | sha256sum | cut -d' ' -f1)
    b1=$(dd if="$card" bs=512 count=1 status=none | sha256sum | cut -d' ' -f1)
    if [[ $b0 = "$b1" ]]; then echo "block0 identical" >>"$out"; else echo "block0 CHANGED" >>"$out"; fi
    now=$(sha_of "$SRC_CARD")
    if [[ $now = "$PIN" ]]; then echo "source card identical" >>"$out"; else echo "source card CHANGED" >>"$out"; fi
    # the post-run copy still carries the pinned kernel
    if python3 -I - "$card" "$SRC_TREE/build/direct/maux/build/MAUXPLAY.SYSTEM" <<'PY'
import subprocess, sys
boot = subprocess.run(['build/tools/a2minix', 'cat', sys.argv[1], '/boot/maux'],
                      capture_output=True, check=True).stdout
sys.exit(0 if boot.find(open(sys.argv[2], 'rb').read()) >= 0 else 1)
PY
    then echo "kernel embedded" >>"$out"; else echo "kernel NOT embedded" >>"$out"; fi
    say "  $m: boots=$boots $(grep -v '^boots=' "$out" | tr '\n' ' ')"
    say "  $m: post-run card sha $(sha_of "$card")"
}

# ------------------------------------------------------------------ a run
run_mode() {  # $1 = mode
    local m="$1" dir rc t0 t1
    dir=$(run_dir "$m")
    say "== run: --$m (1 MAME boot, jumper '${A2_SSC_IRQ:-off}') =="
    # never destroy a previous attempt's evidence: archive it first
    if [[ -d $dir ]]; then
        local n=1
        while [[ -d $dir.attempt-$n ]]; do n=$((n + 1)); done
        mv "$dir" "$dir.attempt-$n"
        say "  archived the previous run dir to $(basename "$dir").attempt-$n"
    fi
    rm -f "$OUT/card-post-$m.hdv" "$OUT/slipd-$m.log"
    t0=$(date +%s)
    set +e
    A2917_CARD="$OUT/card-$m.hdv" A2917_GUEST=$(guest_for "$m") A2917_DIRTAG="a2957-$m" \
        A2917_CHECK="$CHECK" "$RUNNER" --"$m" >"$OUT/runner-$m.log" 2>&1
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
        grep -q 'source card identical' "$OUT/postrun-$m.txt" || { say "  FAIL: $m source card changed"; FAILED=1; }
        grep -q 'kernel embedded' "$OUT/postrun-$m.txt" || { say "  FAIL: $m post-run card lost the pinned kernel"; FAILED=1; }
    done
    left=$(emu_container_left)
    say "  containers left: $left"
    [[ $left = 0 ]] || FAILED=1
    say "== MAME boots: $total (target 2, budget 3) =="
    # A2-957: return the verdict.  `final | tee` runs this in a subshell, so a
    # FAILED=1 assignment could not reach the caller and the wrapper exited 0
    # on a FAIL -- the caller must read PIPESTATUS[0].
    if [[ $FAILED = 0 ]]; then say "test-a2957-mame: PASS"; return 0
    else say "test-a2957-mame: FAIL"; return 1; fi
}

if (( CHECKONLY )); then
    say "== check-only: re-scoring the retained runs (0 MAME boots) =="
    for m in "${MODES[@]}"; do
        [[ -f $OUT/slipd-$m.log ]] && cp "$OUT/slipd-$m.log" "$NETDIR/slipd.log"
        postrun "$m"
        if [[ -d $NETDIR/run-a2957-$m ]]; then
            set +e
            python3 "$CHECK" "$NETDIR/run-a2957-$m" "$NETDIR" "$m" | tee "$NETDIR/run-a2957-$m/scorecard.txt"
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
