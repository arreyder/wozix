#!/usr/bin/env bash
# A2-753: boot the already-staged Phase 5 card with the diagnostic smoke
# (scripts/m7-phase5-diag-df.msh) staged as BIN/P5DIAG, and OCR the
# screen. One MAME launch. The last marker in the transcript names the
# statement that hung.
#   bash scripts/m7-phase5-diag-run.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
# A2-756: the diag script and output dir are overridable so one runner
# covers every order-inverted probe (A2-753 df-order, A2-756 cutover-first).
DIAG="${1:-$ROOT/scripts/m7-phase5-diag-df.msh}"
TAG="${2:-a2753-diag}"
CARD="$ROOT/build/m7-phase5/card.hdv"
OUT="$ROOT/build/emu/$TAG"
[[ -f $CARD ]] || { echo "diag-run: stage the card first (test-m7-phase5-mame.sh --stage-only)"; exit 1; }
export MAME_ROMPATH="build/roms/mame;build/sliproms"
ACX="$ROOT/toolchains/.install/bin/acx"
A2SCREEN="$ROOT/build/tools/a2screen"
FONT="$ROOT/build/roms/mame/apple2ee/342-0265-a.chr"
[[ -f $A2SCREEN ]] || go build -o "$A2SCREEN" ./cmd/a2screen
rm -rf "$OUT"; mkdir -p "$OUT"
cp -f "$CARD" "$OUT/card.hdv"
"$ACX" mkdir -d "$OUT/card.hdv" BIN >/dev/null 2>&1 || true
"$ACX" delete -d "$OUT/card.hdv" -n P5DIAG >/dev/null 2>&1 || true
"$ACX" import -f -d "$OUT/card.hdv" --raw -t TXT -a 0 --dir=BIN -n P5DIAG \
    "$DIAG" >/dev/null
"$ACX" export --raw -d "$OUT/card.hdv" -o "$OUT/diag.out" BIN/P5DIAG >/dev/null
cmp -s "$OUT/diag.out" "$DIAG" \
    || { echo "diag-run: P5DIAG import/export mismatch"; exit 1; }
echo "diag-run: P5DIAG staged $(stat -c %s "$DIAG") B from $DIAG"
sha256sum "$DIAG" | cut -d' ' -f1 > "$OUT/diag.sha256"
scripts/emu-run.sh -i "$OUT/card.hdv" -o "$OUT/run1" -p target -d apple2ee \
    -t 900 -e A2_CAPS=off -e A2_KEY_DELAY=2400 -e A2_LIVE=1 \
    -e A2_MEMDUMPS="${A2_MEMDUMPS:-}" \
    -e $'A2_KEYS=msh /bin/P5DIAG\r' >"$OUT/emu.log" 2>&1 &
EMU_PID=$!
i=0
while [[ ! -d $OUT/run1/cfg ]] && kill -0 "$EMU_PID" 2>/dev/null; do
    sleep 0.1; i=$((i + 1)); (( i > 600 )) && break
done
mkdir -p "$OUT/run1/ctl" "$OUT/run1/snaps"
: > "$OUT/run1/transcript.txt"
start=$(date +%s)
n=0
while kill -0 "$EMU_PID" 2>/dev/null; do
    if (( $(date +%s) - start > 420 )); then break; fi
    touch "$OUT/run1/ctl/snap"
    i=0
    while [[ ! -f $OUT/run1/ctl/snap.done && $i -lt 200 ]]; do sleep 0.05; i=$((i + 1)); done
    if [[ -f $OUT/run1/ctl/snap.done ]]; then
        rm -f "$OUT/run1/ctl/snap.done"
        for png in $(ls -t "$OUT"/run1/*.png 2>/dev/null || true); do
            n=$((n + 1))
            mv "$png" "$OUT/run1/snaps/$(printf '%05d' "$n").png"
            "$A2SCREEN" -font "$FONT" "$OUT/run1/snaps/$(printf '%05d' "$n").png" \
                >>"$OUT/run1/transcript.txt" 2>/dev/null || true
        done
    fi
    if grep -q "DIAG-DONE" "$OUT/run1/transcript.txt" 2>/dev/null; then break; fi
done
touch "$OUT/run1/ctl/exit" 2>/dev/null || true
wait "$EMU_PID" 2>/dev/null || true
EMU_PID=""
echo "diag-run: $n captures in $OUT/run1"
grep -aE "^[DQ][1-9]-|DIAG-DONE" "$OUT/run1/transcript.txt" | tail -14 || true
