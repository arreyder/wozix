#!/bin/sh
# stage-preflight.sh -- shared fresh-checkout preflight for HOST-only stage
# runners (A2-634). Sourced, not executed:
#
#   . "$ROOT/scripts/lib/stage-preflight.sh"
#   stage_preflight_env "$ROOT"          # build/ dir, GOFLAGS, toolchain check
#   stage_make bin/maux-llvm/iotop.bin   # absolute Makefile target
#
# Why it exists: the same class of failure has bitten five times (A2-600,
# A2-601, A2-602, A2-610/A2-612/A2-627, A2-633). A runner that assumes the
# caller's worktree already has build/ dies in the compiler-stamp rule with
# "Directory nonexistent"; a runner that spells a Makefile target relative to
# the repo root can never match, because $(BIN) is absolute
# (ROOT := $(abspath .), Makefile:8,10,40). Both are silent on the machine
# where the runner was written and loud on a fresh checkout.

# stage_preflight_env ROOT
#   Creates build/, exports the GOFLAGS the gate stages use, and fails closed
#   if the toolchain link is missing. Sets STAGE_PREFLIGHT_ROOT for stage_make.
stage_preflight_env() {
    STAGE_PREFLIGHT_ROOT=${1:?stage-preflight: repo root required}
    STAGE_TOOLCHAINS="$STAGE_PREFLIGHT_ROOT/toolchains/.install"
    export GOFLAGS="${GOFLAGS:--buildvcs=false}"
    mkdir -p "$STAGE_PREFLIGHT_ROOT/build/reports"
    if [ ! -d "$STAGE_TOOLCHAINS" ]; then
        echo "stage-preflight: $STAGE_TOOLCHAINS missing -- link the toolchain" \
             "(wozix/toolchains/.install) or run the fetch script" >&2
        return 1
    fi
    return 0
}

# stage_make TARGET
#   Runs make with TARGET resolved under the repo's build/ directory, i.e. the
#   absolute spelling $(BIN) demands. One target per call: call it twice for
#   two binaries. Call stage_preflight_env first.
#   A2-640: -C into the root first, so an off-cwd caller cannot silently
#   no-op: without a makefile GNU make treats an existing absolute target
#   as up to date and the script would then validate stale binaries.
stage_make() {
    [ -n "${STAGE_PREFLIGHT_ROOT:-}" ] || {
        echo "stage-preflight: call stage_preflight_env first" >&2
        return 1
    }
    _sp_target=$1
    shift
    make -C "$STAGE_PREFLIGHT_ROOT" "$STAGE_PREFLIGHT_ROOT/build/$_sp_target" "$@"
}
