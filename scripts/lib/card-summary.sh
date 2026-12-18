#!/bin/sh
# card-summary.sh -- the one parseable final-card line (CB-11, A2-1582).
# Sourced, not executed:
#
#   . "$ROOT/scripts/lib/card-summary.sh"
#   card_summary_line "$OUT"          # CARD_SHA256=<sha> SIZE=<bytes> PATH=<path>
#
# Why it exists: build-direct-workstation-image.sh printed an intermediate
# hash table mid-flow (before the hardlink/chmod finalization), so tailing
# the build log could pick a card SHA the finished image no longer had, and
# the MAME smoke scripts reported the sha in prose only.  One helper keeps
# the format identical everywhere and lets the fail-fast suite assert it.
#
# card_summary_line FILE [PREFIX] -- prints the summary line, or returns 1
# (with a diagnostic) when FILE is missing/empty.
card_summary_line() {
    [ -n "${1:-}" ] && [ -f "$1" ] || {
        echo "card-summary: no image file '${1:-}'" >&2
        return 1
    }
    _cs_sha=$(sha256sum -- "$1" | cut -d' ' -f1)
    _cs_size=$(stat -c %s -- "$1")
    printf 'CARD_SHA256=%s SIZE=%s PATH=%s\n' "$_cs_sha" "$_cs_size" "$1"
}
