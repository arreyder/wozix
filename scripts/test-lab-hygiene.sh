#!/bin/sh
# test-lab-hygiene.sh -- A2-875. HOST-only: a fake docker/nproc, no MAME.
#  1. no harness kills containers it did not name
#  2. the shared cleanup removes exactly the names it made
#  3. the parallel build width leaves cores free
#  4. the Bank-59 build tolerates a failed e2e stage only for the pinned image
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SELF=scripts/test-lab-hygiene.sh
T=$(mktemp -d "${TMPDIR:-/tmp}/a2hygiene.XXXXXX")
trap 'rm -rf "$T"' EXIT INT TERM
fails=0
ok() { echo "  ok  $1"; }
bad() { echo "  BAD $1"; fails=$((fails + 1)); }
cd "$ROOT"

# 1. static: an image-wide filter, or `docker ps` feeding kill/stop/rm
hits=$(grep -rnE 'ancestor=|docker +ps[^|]*\|.*docker +(kill|stop|rm)|docker +(kill|stop|rm)[^#]*\$\( *docker +ps' \
    scripts emulator 2>/dev/null | grep -v "^$SELF:" || true)
if [ -z "$hits" ]; then ok "no image-wide container kill"; else bad "unscoped docker cleanup:"; echo "$hits"; fi
for f in $(grep -lE 'emu_container_(new|cleanup)' scripts/test-*.sh | grep -v "$SELF"); do
    # every boot in a harness that cleans up by name must be named
    unnamed=$(grep -nE '^[[:space:]]*scripts/emu-run\.sh ' "$f" | grep -v -- ' -n ' || true)
    if [ -z "$unnamed" ]; then ok "$f names its boots"; else bad "$f boots without -n: $unnamed"; fi
done

# 2. behaviour: only this run's names, and nothing when it made none
mkdir -p "$T/bin"
printf '#!/bin/sh\necho "$*" >> "%s/docker.log"\n' "$T" > "$T/bin/docker"
chmod +x "$T/bin/docker"
(
    PATH="$T/bin:$PATH"
    . "$ROOT/scripts/lib/emu-container.sh"
    emu_container_cleanup
    [ ! -f "$T/docker.log" ] || exit 1
    emu_container_new a
    emu_container_new b
    [ "$a" != "$b" ] || exit 1
    emu_container_cleanup
    printf 'rm -f %s\nrm -f %s\n' "$a" "$b" | cmp -s - "$T/docker.log"
) && ok "cleanup removes exactly its own containers" || bad "cleanup docker calls: $(cat "$T/docker.log" 2>/dev/null)"

# 3. width: min(12, max(1, nproc-4)), A2_MAKE_JOBS wins
. "$ROOT/scripts/lib/stage-preflight.sh"
for pair in 1:1 4:1 5:1 8:4 16:12 64:12; do
    printf '#!/bin/sh\necho %s\n' "${pair%:*}" > "$T/bin/nproc"
    chmod +x "$T/bin/nproc"
    got=$(unset A2_MAKE_JOBS; PATH="$T/bin:$PATH" stage_jobs)
    [ "$got" = "${pair#*:}" ] || bad "nproc ${pair%:*}: width $got, want ${pair#*:}"
done
[ "$(A2_MAKE_JOBS=3 stage_jobs)" = 3 ] || bad "A2_MAKE_JOBS ignored"
ok "build width table"

# 4. Bank-59: a stand-in e2e stage that writes an image and exits as told
mkdir -p "$T/wt/scripts" "$T/wt/build/m7e2e"
printf 'printf pinned > "$T_IMG"\n[ -n "${T_BODY:-}" ] && printf %%s "$T_BODY" > "$T_IMG"\n[ -z "${T_NOIMG:-}" ] || rm -f "$T_IMG"\nexit "$T_RC"\n' \
    > "$T/wt/scripts/test-m7-vfs-e2e.sh"
export T_IMG="$T/wt/build/m7e2e/bank59_vfs.bin"
printf pinned | sha256sum | cut -d' ' -f1 > "$T/pin"
b59() { rm -f "$T_IMG"; stage_build_b59 "$T/wt" "$T/pin" "$T/b59.log" 2>/dev/null; }
T_RC=0 b59 && ok "a clean e2e stage passes" || bad "clean e2e stage rejected"
T_RC=1 b59 && [ -f "$T_IMG" ] && ok "failed stage with the pinned image passes" || bad "pinned image rejected"
if T_RC=1 T_BODY=other b59 || [ -f "$T_IMG" ]; then bad "unpinned image accepted or left behind"; else ok "an unpinned image is refused and removed"; fi
if T_RC=1 T_NOIMG=1 b59; then bad "no image accepted"; else ok "no image fails"; fi

[ "$fails" = 0 ] || { echo "test-lab-hygiene: FAIL ($fails)"; exit 1; }
echo "test-lab-hygiene: PASS"
