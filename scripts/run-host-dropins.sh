#!/usr/bin/env bash
# Discover and execute standalone *.py / *.sh test drop-ins in sorted order.
# Uses mapfile + </dev/null so a child script reading stdin can never consume
# subsequent drop-in filenames (CI-04), propagates find failures fatally (CI-03),
# and logs any cardless --host-only deferrals explicitly.
#
# Usage: scripts/run-host-dropins.sh <dir> [all|host-only] [card_path]
set -euo pipefail
ulimit -c 0

DIR=${1:?usage: $0 <dir> [all|host-only] [card_path]}
MODE=${2:-all}
CARD=${3:-}
# A2-3819: optional bounded parallel drop-in execution.  Default 1 keeps the
# historical sorted sequential behavior for standalone callers and tests.
JOBS=${A2_DROPINS_JOBS:-1}
case "$JOBS" in
    ''|*[!0-9]*|0)
        echo "run-host-dropins: A2_DROPINS_JOBS must be a positive integer (got '$JOBS')" >&2
        exit 2
        ;;
esac

if [[ ! -d $DIR ]]; then
    echo "run-host-dropins: directory not found: $DIR" >&2
    exit 2
fi

raw_list=$(find "$DIR" -maxdepth 1 -type f \( -name '*.py' -o -name '*.sh' \) | LC_ALL=C sort)
mapfile -t dropins <<< "$raw_list"
if (( JOBS <= 1 )); then
    for dropin in "${dropins[@]}"; do
        [[ -n $dropin ]] || continue
        if [[ $MODE == host-only ]]; then
            if [[ -z $CARD || ! -f $CARD ]] && ! head -n 10 "$dropin" | grep -q '^# a2-host-only:[[:space:]]*yes'; then
                echo "host-dropins: deferred $(basename "$dropin") to --full (staged card not present and no '# a2-host-only: yes')" >&2
                continue
            fi
        fi
        echo "== host-scripts: drop-in $(basename "$dropin") =="
        case "$dropin" in
            *.py) python3 -I -B "$dropin" </dev/null ;;
            *.sh) bash "$dropin" </dev/null ;;
        esac
    done
    exit 0
fi

active=()
for dropin in "${dropins[@]}"; do
    [[ -n $dropin ]] || continue
    if [[ $MODE == host-only ]]; then
        if [[ -z $CARD || ! -f $CARD ]] && ! head -n 10 "$dropin" | grep -q '^# a2-host-only:[[:space:]]*yes'; then
            echo "host-dropins: deferred $(basename "$dropin") to --full (staged card not present and no '# a2-host-only: yes')" >&2
            continue
        fi
    fi
    active+=("$dropin")
done
total=${#active[@]}
if (( total == 0 )); then
    exit 0
fi
td=$(mktemp -d "${TMPDIR:-/tmp}/a2-dropins.XXXXXX")
trap 'rm -rf "$td"' EXIT
printf '0\n' >"$td/next"
rm -f "$td/failed"
echo "host-dropins: running $total drop-ins with -P$JOBS"
worker() {
    local idx dropin base rc
    set +e
    while :; do
        exec 8>"$td/claim.lock"
        flock 8
        if [[ -e "$td/failed" ]]; then
            flock -u 8; exec 8>&-
            return 0
        fi
        idx=$(cat "$td/next")
        if (( idx >= total )); then
            flock -u 8; exec 8>&-
            return 0
        fi
        idx=$((idx + 1))
        printf '%s\n' "$idx" >"$td/next"
        flock -u 8; exec 8>&-
        dropin=${active[$((idx - 1))]}
        base=$(basename "$dropin")
        echo "== host-scripts: drop-in $base ==" >"$td/log.$idx"
        case "$dropin" in
            *.py) python3 -I -B "$dropin" </dev/null >>"$td/log.$idx" 2>&1 ;;
            *.sh) bash "$dropin" </dev/null >>"$td/log.$idx" 2>&1 ;;
        esac
        rc=$?
        printf '%s\n' "$rc" >"$td/rc.$idx"
        if (( rc != 0 )); then
            echo "run-host-dropins: drop-in $base FAIL rc=$rc" >>"$td/log.$idx"
            : >"$td/failed"
            return 1
        fi
    done
}
pids=()
width=$JOBS
(( width <= total )) || width=$total
for ((w = 1; w <= width; w++)); do
    worker &
    pids+=("$!")
done
failed=0
for pid in "${pids[@]}"; do
    wait "$pid" || failed=1
done
for ((i = 1; i <= total; i++)); do
    if [[ -f "$td/log.$i" ]]; then
        cat "$td/log.$i"
    fi
done
if [[ -e "$td/failed" ]] || (( failed != 0 )); then
    echo "run-host-dropins: FAIL (one or more drop-ins failed)" >&2
    exit 1
fi
