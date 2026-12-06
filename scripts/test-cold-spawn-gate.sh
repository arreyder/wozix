#!/usr/bin/env bash
# Integration gate stage `cold-spawn` (docs/integration/gate.md): run the
# focused patch-0012 MAME suite (scripts/test-cold-spawn.py, all cases) on a
# DISPOSABLE git worktree of the exact patched maux tree that the
# `maux-image` stage built (third_party/src/maux-patched). The suite writes
# generated fixtures into its --maux tree, so it never runs on the real one.
# Needs: os/maux/build.sh patched (maux-image stage), merlin32 from
# toolchains/.install/maux-tools, Docker image apple2-lab:dev, roms/mame.
# Output: build/reports/integration-gate/cold-spawn/<case>/evidence.json and
# summary.json; exit nonzero if any case fails.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PATCHED="$ROOT/third_party/src/maux-patched"
CLONE="$ROOT/third_party/src/maux-patched"
WORK="$ROOT/build/cold-spawn/maux"
OUT="$ROOT/build/reports/integration-gate/cold-spawn"
[[ -f $PATCHED/build/MAUXPLAY.SYSTEM ]] || { echo "cold-spawn: run os/maux/build.sh patched first" >&2; exit 1; }
head=$(git -C "$PATCHED" rev-parse HEAD)
git -C "$CLONE" worktree remove --force "$WORK" >/dev/null 2>&1 || rm -rf "$WORK"
git -C "$CLONE" worktree prune
mkdir -p "$(dirname "$WORK")"
git -C "$CLONE" worktree add -q --detach "$WORK" "$head"
ln -s "$PATCHED/.deps" "$WORK/.deps"      # pinned PLASMA/a2til/mandoc, read only
export PATH="$ROOT/toolchains/.install/maux-tools/bin:$PATH"
make -C "$WORK" vendor-prodos vendor-merlin >/dev/null
rm -rf "$OUT"
echo "cold-spawn: maux $head (patches: $(git -C "$WORK" log --oneline 599db109a251b7e774198aaeadbb632b77592975..HEAD | wc -l))"
python3 -I -B "$ROOT/scripts/test-cold-spawn.py" --maux "$WORK" --roms "$ROOT/roms/mame" --out "$OUT"
