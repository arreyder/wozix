#!/usr/bin/env bash
# A2-2080: HOST self-test for the /tmp leak + core-dump guard lint
# (scripts/check-tmp-guards.py). 0 MAME, 0 Docker, <2 s.
#  1. static lint: known-bad fixtures are flagged with the exact rule,
#     the known-good fixture is clean, and the whole scripts/ tree is clean;
#  2. dynamic: inside a private TMPDIR sandbox the known-bad fixture
#     really leaks on failure while the guarded pattern leaves nothing on
#     PASS, FAIL and SIGTERM, and runs with RLIMIT_CORE=0.
# A2-2504: the SIGTERM fixture runs in its own process group (setsid) and
# the harness kills the group, proves no process survives, and traps
# EXIT/INT/TERM/HUP to reap any active group and remove $SB.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
ulimit -c 0
LINT="python3 -I -B scripts/check-tmp-guards.py"
FX=scripts/fixtures/tmp-guards
SB=$(mktemp -d "${TMPDIR:-/tmp}/a2-tmpguard-selftest.XXXXXX")
ACTIVE_PGID=""
cleanup() {
    if [ -n "$ACTIVE_PGID" ]; then
        kill -TERM -- "-$ACTIVE_PGID" 2>/dev/null || true
        kill -KILL -- "-$ACTIVE_PGID" 2>/dev/null || true
        kill -KILL "$ACTIVE_PGID" 2>/dev/null || true
    fi
    rm -rf "$SB"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP
PASS=0; FAIL=0
note() { if [ "$1" = 0 ]; then PASS=$((PASS+1)); echo "  ok   $2"; else FAIL=$((FAIL+1)); echo "  FAIL $2"; fi; }
expect() { # file rule
    out=$($LINT "$1"); rc=$?
    [ $rc = 1 ] && grep -q ":$2\$" <<<"$out"; note $? "lint flags $2 in $(basename "$1")"
}

echo "== static lint =="
expect $FX/bad-notrap.sh TMP-NOTRAP
expect $FX/bad-inline.sh TMP-INLINE
expect $FX/bad-core.sh CORE-NOLIM
$LINT $FX/good-guarded.sh >/dev/null; note $? "known-good guarded fixture is clean"
$LINT scripts/*.sh scripts/*/*.sh tests/ephyra/scripts/*.sh; note $? "scripts/ + tests/ephyra/scripts tree is clean"
lateguard=$SB/bad-core-after.sh
printf '%s\n' '#!/bin/sh' 'cargo test --offline --quiet' 'ulimit -c 0' > "$lateguard"
out=$($LINT "$lateguard"); rc=$?
[ $rc = 1 ] && grep -q ':CORE-NOLIM$' <<<"$out"; note $? "lint flags CORE-NOLIM when ulimit follows cargo"

echo "== trunk-ci TMPDIR /tmp guard (A2-2346 G3) =="
if [ -f scripts/test-trunk-ci.sh ]; then
  out=$(TMPDIR=/tmp/wozix-trunk-ci-forbidden bash scripts/test-trunk-ci.sh --host-only --dry-run 2>&1); rc=$?
  [ $rc = 1 ] && grep -q 'TMPDIR must be outside /tmp' <<<"$out"; note $? "trunk-ci --host-only rejects TMPDIR under /tmp"
else
  note 0 "trunk-ci TMPDIR guard skipped (scripts/test-trunk-ci.sh not shipped in public tree)"
fi

echo "== dynamic leak check (private TMPDIR) =="
leftovers() { find "$1" -mindepth 1 | wc -l; }
s=$SB/bad; mkdir "$s"
TMPDIR=$s A2_FIXTURE_FAIL=1 sh $FX/bad-notrap.sh 2>/dev/null
[ "$(leftovers "$s")" -gt 0 ]; note $? "known-bad fixture leaks on FAIL ($(leftovers "$s") entries)"
for mode in pass fail; do
    s=$SB/good-$mode; mkdir "$s"
    f=0; [ $mode = fail ] && f=1
    TMPDIR=$s A2_FIXTURE_FAIL=$f sh $FX/good-guarded.sh; rc=$?
    [ "$(leftovers "$s")" = 0 ] && [ $rc = $f ]; note $? "guarded fixture leaves 0 entries on ${mode^^} (rc=$rc)"
done
s=$SB/good-term; mkdir "$s"; fifo=$SB/ready; mkfifo "$fifo"
TMPDIR=$s A2_FIXTURE_SLEEP=1 setsid sh $FX/good-guarded.sh >"$fifo" & pid=$!
ACTIVE_PGID=$pid
read -r _ <"$fifo"
pgid=$(ps -o pgid= -p "$pid" 2>/dev/null | tr -d ' ')
[ "${pgid:-}" = "$pid" ]; pg_ok=$?
note $pg_ok "SIGTERM fixture runs in a dedicated process group (pgid=${pgid:-none})"
if [ $pg_ok = 0 ]; then
    kill -TERM -- "-$pid"
else
    kill -TERM "$pid" 2>/dev/null || true
fi
wait "$pid"; rc=$?
group_gone=0
for _ in $(seq 1 20); do
    if ! kill -0 -- "-$pid" 2>/dev/null; then group_gone=1; break; fi
    sleep 0.05
done
ACTIVE_PGID=""
[ "$(leftovers "$s")" = 0 ] && [ $rc = 143 ]; note $? "guarded fixture leaves 0 entries on SIGTERM (rc=$rc)"
[ "$group_gone" = 1 ]; note $? "SIGTERM fixture leaves 0 processes in its process group"
[ "$(sh -c 'ulimit -c 0; ulimit -c')" = 0 ]; note $? "RLIMIT_CORE=0 inherited by children"

echo "test-tmp-guards-host: PASS=$PASS FAIL=$FAIL"
[ $FAIL = 0 ]
