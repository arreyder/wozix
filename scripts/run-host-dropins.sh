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

if [[ ! -d $DIR ]]; then
    echo "run-host-dropins: directory not found: $DIR" >&2
    exit 2
fi

raw_list=$(find "$DIR" -maxdepth 1 -type f \( -name '*.py' -o -name '*.sh' \) | LC_ALL=C sort)
mapfile -t dropins <<< "$raw_list"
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
