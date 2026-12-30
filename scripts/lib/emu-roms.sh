#!/bin/sh
# emu-roms.sh -- resolve the host MAME romset for the Apple II drivers
# (CB-11, A2-1582).  Sourced, not executed:
#
#   . "$ROOT/scripts/lib/emu-roms.sh"
#   dir=$(a2_mame_roms_dir "$ROOT")          # first usable dir, or nothing
#   dir=$(a2_mame_roms_require "$ROOT" TAG)  # ... plus a fail-fast diagnostic
#
# Why it exists: the ROMs live outside every worktree (never committed;
# roms/.gitignore).  A worktree's `$(dirname "$ROOT")` is the worktrees
# directory, so the old `$(dirname "$ROOT")/<main-checkout>/roms/mame`
# fallback only worked in the main checkout: fresh worktrees silently found
# "no MAME ROMs" (or a half-staged copy) and the failure surfaced deep in
# MAME instead of before Docker.  This resolver is the single source of
# truth, and every candidate is checked for the machine's core files.
#
# "Usable" requires `apple2ee/` with the two 8 KiB ROM halves the //e boot
# needs.  Full `mame -verifyroms` is NOT required: the canonical host set
# reports a checksum/device-set gap in MAME's dependency walk yet boots
# normally -- the A2-1547/A2-1556 runs used exactly this set (A2-1578's
# `verifyroms`-based skip was too conservative; CB-11).

# a2_mame_roms_candidates ROOT -- one candidate dir per line, in order.
a2_mame_roms_candidates() {
    _a2r_root=${1:-$PWD}
    [ -n "${A2_MAME_ROMS:-}" ] && printf '%s\n' "$A2_MAME_ROMS"
    printf '%s\n' "$_a2r_root/roms/mame"
    printf '%s\n' "$_a2r_root/build/roms/mame"
    # Sibling checkouts (the main lab checkout beside a linked worktree,
    # or any other checkout sharing this parent): discovered by glob, so
    # no checkout directory name is baked in. The git common dir also
    # names the main checkout directly, even inside a linked worktree.
    for _a2r_c in "$(dirname "$_a2r_root")"/*/roms/mame \
                  "$(dirname "$(dirname "$_a2r_root")")"/*/roms/mame; do
        printf '%s\n' "$_a2r_c"
    done
    _a2r_common=$(git -C "$_a2r_root" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
    if [ -n "$_a2r_common" ]; then
        printf '%s\n' "$(dirname "$_a2r_common")/roms/mame"
    fi
    # A2_MAME_ROMS_FALLBACK is a test/portability hook; no developer-specific
    # default path (A2-3084). CI links $ROOT/roms/mame to /roms/mame.
    if [ -n "${A2_MAME_ROMS_FALLBACK:-}" ]; then
        printf '%s\n' "$A2_MAME_ROMS_FALLBACK"
    fi
}

# a2_mame_roms_usable DIR -- 0 when DIR has the apple2ee core ROM files.
a2_mame_roms_usable() {
    [ -n "${1:-}" ] && [ -f "$1/apple2ee/342-0303-a.e8" ] &&
        [ -f "$1/apple2ee/342-0304-a.e10" ]
}

# a2_mame_roms_dir [ROOT] -- print the first usable candidate, else nothing.
a2_mame_roms_dir() {
    _a2r_root=${1:-$PWD}
    if [ -n "${A2_MAME_ROMS:-}" ] && a2_mame_roms_usable "$A2_MAME_ROMS"; then
        printf '%s\n' "$A2_MAME_ROMS"
        return 0
    fi
    for _a2r_c in "$_a2r_root/roms/mame" "$_a2r_root/build/roms/mame" \
                  "$(dirname "$_a2r_root")"/*/roms/mame \
                  "$(dirname "$(dirname "$_a2r_root")")"/*/roms/mame; do
        a2_mame_roms_usable "$_a2r_c" && { printf '%s\n' "$_a2r_c"; return 0; }
    done
    _a2r_common=$(git -C "$_a2r_root" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
    if [ -n "$_a2r_common" ]; then
        _a2r_c="$(dirname "$_a2r_common")/roms/mame"
        a2_mame_roms_usable "$_a2r_c" && { printf '%s\n' "$_a2r_c"; return 0; }
    fi
    if [ -n "${A2_MAME_ROMS_FALLBACK:-}" ]; then
        a2_mame_roms_usable "$A2_MAME_ROMS_FALLBACK" && { printf '%s\n' "$A2_MAME_ROMS_FALLBACK"; return 0; }
    fi
    return 1
}

# a2_mame_roms_require [ROOT] [TAG] -- print the dir or fail with the
# candidate list and how to fix it (staging never touches Git).
a2_mame_roms_require() {
    _a2r_dir=$(a2_mame_roms_dir "${1:-$PWD}")
    if [ -z "$_a2r_dir" ]; then
        echo "${2:-emu-roms}: no usable apple2ee romset (need apple2ee/342-0303-a.e8 + 342-0304-a.e10); set A2_MAME_ROMS or stage one under <root>/build/roms/mame; candidates:" >&2
        a2_mame_roms_candidates "${1:-$PWD}" | sed 's/^/  /' >&2
        return 1
    fi
    printf '%s\n' "$_a2r_dir"
}
