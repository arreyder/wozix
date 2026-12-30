#!/usr/bin/env bash
# Fast parallel builder for maux LLVM-MOS userland tools (caps at nproc-4 = 12 cores
# by default to keep 4 cores free for MAME serial pacing, Docker, and host UI).
# Usage:
#   a2build-fast <worktree> [tool1 tool2 ...]
# If no tool names are given, builds all apps/maux/*.c targets in parallel.
set -euo pipefail
ROOT=${1:?usage: a2build-fast <worktree> [tool1 tool2 ...]}
shift
ROOT=$(cd "$ROOT" && pwd)
_ncpu=$(nproc)
_def_jobs=$(( _ncpu > 4 ? _ncpu - 4 : 1 ))
(( _def_jobs > 12 )) && _def_jobs=12
JOBS="${A2_BUILD_JOBS:-${A2_MAKE_JOBS:-$_def_jobs}}"

# Build shared SDK archive once first so parallel links never race libmaux.a
make -C "$ROOT" -j"$JOBS" "$ROOT/build/sdk/maux/libmaux.a" "$ROOT/build/sdk/maux/crt0.o"

targets=()
if (($# > 0)); then
    for t in "$@"; do
        targets+=("$ROOT/build/bin/maux-llvm/${t%.bin}.bin")
    done
else
    for src in "$ROOT"/apps/maux/*.c; do
        name=$(basename "$src" .c)
        targets+=("$ROOT/build/bin/maux-llvm/${name}.bin")
    done
fi

echo "a2build-fast: building ${#targets[@]} target(s) with -j$JOBS in $ROOT"
make -C "$ROOT" -j"$JOBS" "${targets[@]}"
