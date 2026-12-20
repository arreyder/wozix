#!/bin/sh
# SKIP != PASS (A2-2180): a required check that cannot run (missing tool,
# env, or fixture) must fail the gate, not exit 0. Source this helper and
# use skip_or_fail for whole-gate prerequisites and note_skip /
# fail_if_skipped for partial (sub-check) skips. The only escape hatch is
# the explicit, greppable A2_ALLOW_SKIP=1 for local diagnostic runs; CI
# and the mandatory gates never set it.
#   . "$ROOT/scripts/lib/skip-guard.sh"
#   skip_or_fail "needs os/maux/build.sh patched and $VR"
#   note_skip "check-n8-aux-init: a2emu65 or the built kernel is absent"
#   fail_if_skipped "test-direct-minix"   # before the final PASS line
SKIP_SEEN=${SKIP_SEEN:-0}
skip_or_fail() {
    echo "SKIP: $*" >&2
    if [ "${A2_ALLOW_SKIP:-0}" = "1" ]; then
        echo "SKIP: allowed by A2_ALLOW_SKIP=1 (diagnostic run only)" >&2
        exit 0
    fi
    echo "SKIP != PASS: required check skipped; set A2_ALLOW_SKIP=1 only for local diagnostics" >&2
    exit 1
}
note_skip() {
    echo "SKIP: $*" >&2
    SKIP_SEEN=1
}
fail_if_skipped() {
    if [ "$SKIP_SEEN" = "1" ] && [ "${A2_ALLOW_SKIP:-0}" != "1" ]; then
        echo "$1: SKIP != PASS: one or more sub-checks skipped" >&2
        exit 1
    fi
}
