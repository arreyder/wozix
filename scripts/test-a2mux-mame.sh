#!/usr/bin/env bash
# A2-1585..A2-1600: reusable one-boot `-nothrottle` MAME harness for the a2mux
# lifecycle (Phase 2 detach/reattach, Phase 3 TERM/geometry + kill, Phase 4
# dynamic client geometry + titles) on the real /dev/ptyN <-> /dev/ptymN pair.
# Renamed from test-a2mux-phase2-mame.sh by A2-1600; a thin wrapper keeps the
# old path working.
#
#   scripts/test-a2mux-mame.sh [--card IMG] [--container NAME]
#                                     [--stamp HEX] [--frames N] [--secs N]
#                                     [--stage-only] [--check-only DIR]
#                                     [--self-test]
#
# --card defaults to build/disks/a2-1585-ws.hdv (the A2-1581 fold card).
# --self-test is HOST-only: argument parsing, script syntax and scorer logic
#   with 0 Docker / 0 MAME.  --stage-only stages the card + guest scripts and
#   prints the plan (0 MAME invocations).  --check-only re-scores a retained
#   $OUT/run at 0 MAME boots.  The default runs exactly one boot in
#   --container (default a2-1585-smoke) and never leaves a container behind.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
export PYTHONDONTWRITEBYTECODE=1

IMG="${A21585_CARD:-$ROOT/build/disks/a2-1585-ws.hdv}"
CNAME="${A21585_CONTAINER:-a2-1585-smoke}"
OUT="${A21585_OUT:-$ROOT/build/a2-1585-phase2}"
FRAMES="${A21585_FRAMES:-120000}"
SECS="${A21585_SECS:-900}"
STAMP="${A21585_STAMP:-}"
STAGE_ONLY=0
CHECK_ONLY=""
SELF_TEST=0
usage() { sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; }

while [ $# -gt 0 ]; do
    case "$1" in
        --card) [ $# -ge 2 ] || { echo "test-a2mux-mame: --card needs IMG" >&2; exit 2; }; IMG=$2; shift 2 ;;
        --container) [ $# -ge 2 ] || { echo "test-a2mux-mame: --container needs NAME" >&2; exit 2; }; CNAME=$2; shift 2 ;;
        --stamp) [ $# -ge 2 ] || { echo "test-a2mux-mame: --stamp needs HEX" >&2; exit 2; }; STAMP=$2; shift 2 ;;
        --frames) [ $# -ge 2 ] || { echo "test-a2mux-mame: --frames needs N" >&2; exit 2; }; FRAMES=$2; shift 2 ;;
        --secs) [ $# -ge 2 ] || { echo "test-a2mux-mame: --secs needs N" >&2; exit 2; }; SECS=$2; shift 2 ;;
        --stage-only) STAGE_ONLY=1; shift ;;
        --check-only) [ $# -ge 2 ] || { echo "test-a2mux-mame: --check-only needs DIR" >&2; exit 2; }; CHECK_ONLY=$2; shift 2 ;;
        --self-test) SELF_TEST=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "test-a2mux-mame: unknown arg $1" >&2; usage >&2; exit 2 ;;
    esac
done
case "$FRAMES" in ''|*[!0-9]*) echo "test-a2mux-mame: --frames must be numeric" >&2; exit 2 ;; esac
case "$SECS" in ''|*[!0-9]*) echo "test-a2mux-mame: --secs must be numeric" >&2; exit 2 ;; esac
[ -n "$CNAME" ] || { echo "test-a2mux-mame: --container must be non-empty" >&2; exit 2; }
case "$CNAME" in *[!A-Za-z0-9_.-]*) echo "test-a2mux-mame: --container has unsafe characters" >&2; exit 2 ;; esac
if [ -n "$STAMP" ] && [ ${#STAMP} -gt 8 ]; then
    echo "note: --stamp '$STAMP' exceeds the guest's 8-hex form; using '${STAMP:0:8}'"
    STAMP=${STAMP:0:8}
fi

# --- scorer matchers (also validated by --self-test) ------------------------
# Both take a decoded text on stdin and a grep -E regex.
marker_present() { grep -qE "$1"; }          # stdin has the marker
marker_absent()  { ! grep -qE "$1"; }        # stdin lacks the marker

if [ "$SELF_TEST" = 1 ]; then
    echo "== A2-1585 harness self-test (0 Docker, 0 MAME) =="
    bad=0
    ck() { if [ "$1" = 0 ]; then echo "  ok   $2"; else echo "  FAIL $2"; bad=$((bad + 1)); fi; }

    # 1. argument parsing
    bash "$0" --bogus >/dev/null 2>&1; [ $? -eq 2 ]; ck $? "unknown arg exits 2"
    bash "$0" --card >/dev/null 2>&1; [ $? -eq 2 ]; ck $? "--card without value exits 2"
    bash "$0" --container >/dev/null 2>&1; [ $? -eq 2 ]; ck $? "--container without value exits 2"
    bash "$0" --frames x >/dev/null 2>&1; [ $? -eq 2 ]; ck $? "non-numeric --frames exits 2"
    bash "$0" --container 'a b' >/dev/null 2>&1; [ $? -eq 2 ]; ck $? "unsafe --container exits 2"
    bash "$0" --card /nonexistent/zz.hdv --stage-only >/dev/null 2>&1; [ $? -eq 2 ]; ck $? "missing --card exits 2 (stage-only)"
    out=$(bash "$0" --help 2>&1); case "$out" in *"MAME harness for the a2mux"*) true;; *) false;; esac; ck $? "--help prints usage"

    # 2. script syntax
    bash -n "$0" 2>/dev/null; ck $? "harness bash -n"
    for s in scripts/a21585-p2a.sh scripts/a21585-p2b.sh; do
        bash -n "$s" 2>/dev/null; ck $? "$s bash -n"
        [ -s "$s" ]; ck $? "$s non-empty"
    done
    [ -s scripts/a21585-phase2.msh ]; ck $? "guest .msh non-empty"
    cr=$(tr '\n' '\r' < scripts/a21585-phase2.msh)
    case "$cr" in *$'\n'*) ck 1 "guest .msh CR conversion removes LF" ;; *) ck 0 "guest .msh CR conversion removes LF" ;; esac
    case "$cr" in *$'\r') ck 0 "guest .msh CR conversion ends CR-terminated" ;; *) ck 1 "guest .msh CR conversion ends CR-terminated" ;; esac
    grep -q '^bye' scripts/a21585-phase2.msh; ck $? "guest .msh ends with bye"

    # 2b. producer command lines stay under the ~30-byte cooked line-buffer
    # budget (the window shell merges longer lines; A2-1585 lost a boot to a
    # 43-byte command that ran together with the next one).  Extract each
    # printf's single-quoted payload and flag any that is 30+ bytes.
    producer_overlong() {
        sed -n "s/^printf '\([^']*\)'.*/\1/p" "$1" |
            awk '{ if (length($0) >= 30) print length($0) ": " $0 }'
    }
    for s in scripts/a21585-p2a.sh scripts/a21585-p2b.sh; do
        ol=$(producer_overlong "$s")
        [ -z "$ol" ]; ck $? "$s producer commands stay under 30 B"
        [ -n "$ol" ] && echo "     over-long: $ol"
    done
    echo "printf 'echo THIS-COMMAND-IS-DEFINITELY-TOO-LONG-FOR-THE-LINE-BUFFER\\r'" > "$ROOT/build/.a21585-oor.sh"
    ol=$(producer_overlong "$ROOT/build/.a21585-oor.sh")
    [ -n "$ol" ]; ck $? "over-long producer command is caught (negative self-test)"
    rm -f "$ROOT/build/.a21585-oor.sh"

    # 3. scorer logic (markers on synthetic decoded text)
    printf 'P2-DETACH-RC=0\nP2-W0-OK\ns1 pid 9 win 1 detached\nP2-W0-REATTACH\nP2-REATTACH-RC=0\nP2-DONE\n' > "$ROOT/build/.a21585-selftest-good"
    printf 'P2-DONE\n' > "$ROOT/build/.a21585-selftest-bad"
    marker_present 'P2-DETACH-RC=0' < "$ROOT/build/.a21585-selftest-good"; ck $? "matcher: detach rc present"
    marker_absent 'P2-DONE' < "$ROOT/build/.a21585-selftest-bad"; [ $? -ne 0 ]; ck $? "matcher: absent check is negative for a present marker"
    marker_absent 's1' < "$ROOT/build/.a21585-selftest-bad"; ck $? "matcher: stale-session absent check"
    marker_present 'detached' < "$ROOT/build/.a21585-selftest-good"; ck $? "matcher: ls detached"
    rm -f "$ROOT/build/.a21585-selftest-good" "$ROOT/build/.a21585-selftest-bad"

    if [ $bad = 0 ]; then echo "test-a2mux-mame: SELF-TEST PASS (0 Docker, 0 MAME)"; exit 0; fi
    echo "test-a2mux-mame: SELF-TEST FAIL ($bad)" >&2; exit 1
fi

[ -f "$IMG" ] || { echo "test-a2mux-mame: no card $IMG (build it or pass --card)" >&2; exit 2; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-a2mux-mame: no a2minix" >&2; exit 1; }
fi

# --- stage ------------------------------------------------------------------
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/a21585-phase2.msh /root/a21585-phase2.msh --mode 0755 >/dev/null || exit 1
    for s in a21585-p2a.sh a21585-p2b.sh; do
        tr '\n' '\r' < "scripts/$s" > "$OUT/$s"
        "$A2M" put "$CARD" "$OUT/$s" "/root/$s" --mode 0755 >/dev/null || exit 1
        "$A2M" cat "$CARD" "/root/$s" > "$OUT/staged-$s" 2>/dev/null
        cmp -s "$OUT/staged-$s" "$OUT/$s" || { echo "staged $s differs" >&2; exit 1; }
    done
    "$A2M" cat "$CARD" /root/a21585-phase2.msh > "$OUT/staged-phase2.msh" 2>/dev/null
    cmp -s "$OUT/staged-phase2.msh" scripts/a21585-phase2.msh || { echo "staged .msh differs" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
fi
if [ "$STAGE_ONLY" = 1 ]; then
    echo "test-a2mux-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi

# --- one boot ---------------------------------------------------------------
if [ -n "$CHECK_ONLY" ]; then
    OUT=$(cd "$CHECK_ONLY" && pwd)
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a2mux-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a2mux-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1)
    [ -n "$FONT" ] || { echo "test-a2mux-mame: no video font" >&2; exit 1; }
    mkdir -p "$OUT/tools"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" go build -o "$OUT/tools/a2screen" ./cmd/a2screen ) \
        >"$OUT/a2screen.build.log" 2>&1 || { echo "test-a2mux-mame: a2screen build failed" >&2; exit 1; }
    A2SCREEN="$OUT/tools/a2screen"
    # One scheduled feed: boot -> the Phase-2 script, which paces itself.
    KEYS=$'\r\rmsh /root/a21585-phase2.msh\r'
    RUN="$OUT/run"
    rm -rf "$RUN"
    trap 'emu_container_cleanup' EXIT INT TERM
    scripts/emu-run.sh -n "$CNAME" -i "$CARD" -o "$RUN" -p target -d apple2ee \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_LIVE=1 \
        -e "A2_KEYS=$KEYS" >"$OUT/emu.log" 2>&1 &
    EMU_PID=$!
    i=0
    while [ ! -d "$RUN/cfg" ] && kill -0 "$EMU_PID" 2>/dev/null; do
        sleep 0.1; i=$((i + 1)); [ "$i" -gt 900 ] && break
    done
    mkdir -p "$RUN/ctl" "$RUN/snaps"
    : >"$OUT/transcript.txt"
    start=$(date +%s); n=0
    while kill -0 "$EMU_PID" 2>/dev/null; do
        now=$(date +%s); [ $((now - start)) -gt 420 ] && break
        touch "$RUN/ctl/snap"
        i=0
        while [ ! -f "$RUN/ctl/snap.done" ] && [ "$i" -lt 400 ]; do sleep 0.05; i=$((i + 1)); done
        [ -f "$RUN/ctl/snap.done" ] || continue
        rm -f "$RUN/ctl/snap.done"
        for png in $(ls -t "$RUN"/*.png 2>/dev/null || true); do
            n=$((n + 1))
            mv "$png" "$RUN/snaps/$(printf '%05d' "$n").png"
            "$A2SCREEN" -font "$FONT" "$RUN/snaps/$(printf '%05d' "$n").png" >>"$OUT/transcript.txt" 2>/dev/null || true
        done
    done
    touch "$RUN/ctl/exit" 2>/dev/null || true
    wait "$EMU_PID" 2>/dev/null || true
    left=$(emu_container_left)
    echo "emu-run done (captures=$n, $(($(date +%s) - start))s real, containers_left=$left)"
    DISK="$RUN/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a2mux-mame: no run disk (see $OUT/emu.log)" >&2; exit 1; }
fi

# --- score ------------------------------------------------------------------
SC="$OUT/scorecard.txt"
: >"$SC"
FAILED=0
check() { if [ "$1" = 0 ]; then echo "  ok   $2" >>"$SC"; else echo "  FAIL $2 ${3:-}" >>"$SC"; FAILED=$((FAILED + 1)); fi; }
guest_text() {
    "$A2M" cat "$DISK" "$1" 2>/dev/null | python3 -c 'import sys;d=sys.stdin.buffer.read();d=bytes(b&0x7f for b in d).replace(b"\r", b"\n");sys.stdout.write(d.decode("ascii","replace"))'
}
guest_size() { "$A2M" cat "$DISK" "$1" 2>/dev/null | wc -c; }
dump() { echo "-- $1:" >>"$SC"; guest_text "$2" | head -c "${3:-200}" | sed 's/^/   /' >>"$SC"; echo >>"$SC"; }

guest_text /root/a21585-start | marker_present 'P2-START'
check $? "guest script started (P2-START)"
guest_text /root/a21585-detach | marker_present 'P2-DETACH-RC=0'
check $? "a2mux -S session detached cleanly, client rc=0 [$(guest_text /root/a21585-detach | head -1)]"
guest_text /root/w | marker_present 'P2-W0-OK'
check $? "window 0 ran its command before detach (P2-W0-OK)"
guest_text /root/a21585-ls1 | marker_present 's1'
check $? "a2mux ls lists session s1 after detach"
guest_text /root/a21585-ls1 | marker_present 'detached'
check $? "a2mux ls reports s1 detached"
guest_text /root/a21585-sessdir1 | marker_present 'a2mux-s1'
check $? "session record /var/run/a2mux-s1 exists after detach"
guest_text /root/a21585-redraw | marker_present 'P2-W0-OK'
check $? "reattach redraw replays the window tail (P2-W0-OK in a2mux -a output)"
guest_text /root/a21585-redraw | marker_present '\[a2mux s1'
check $? "reattach renders the session status line"
guest_text /root/a21585-reattach | marker_present 'P2-REATTACH-RC=0'
check $? "a2mux -a reattach client exited 0 [$(guest_text /root/a21585-reattach | head -1)]"
guest_text /root/r | marker_present 'P2-REATTACH'
check $? "reattached window ran its command (P2-W0-REATTACH)"
guest_text /root/a21585-ls2 | marker_absent 's1'
check $? "a2mux ls after teardown has no stale s1"
guest_text /root/a21585-sessdir2 | marker_absent 'a2mux-s1'
check $? "session record removed at teardown"
if guest_text /root/a21585-psa | marker_present 'a2mux'; then
    check 1 "ps after the session has no a2mux process"
else
    check 0 "ps after the session has no a2mux process"
fi
if [ -n "$STAMP" ]; then
    guest_text /root/a21585-psb | marker_present "$STAMP"; check $? "pre-run ps carries the release stamp"
fi
nb=$(guest_text /root/a21585-psb | grep -c 'msh')
na=$(guest_text /root/a21585-psa | grep -c 'msh')
[ "$na" = "$nb" ]; check $? "ps msh count unchanged (before=$nb after=$na)"
pb=$(guest_text /root/a21585-nsb | grep -oE 'active pipes: [0-9]+ / [0-9]+' | head -1)
pa=$(guest_text /root/a21585-nsa | grep -oE 'active pipes: [0-9]+ / [0-9]+' | head -1)
ob=$(guest_text /root/a21585-nsb | grep -oE 'open files: +[0-9]+ / [0-9]+' | head -1)
oa=$(guest_text /root/a21585-nsa | grep -oE 'open files: +[0-9]+ / [0-9]+' | head -1)
[ -n "$pb" ] && [ "$pb" = "$pa" ] && [ -n "$ob" ] && [ "$ob" = "$oa" ]
check $? "pipes + open files identical before/after ('$pb' vs '$pa'; '$ob' vs '$oa')"
guest_text /root/a21585-done | marker_present 'P2-DONE'
check $? "guest script reached P2-DONE"

# --- A2-1595/1600 phase 3: TERM + dynamic geometry + kill ---
guest_text /root/t | marker_present '^vt100'
check $? "window child env: TERM=vt100"
guest_text /root/a21595-c1 | marker_present '^132'
check $? "wide client (132x40): window COLUMNS=132"
guest_text /root/a21595-l1 | marker_present '^40'
check $? "wide client (132x40): window LINES=40"
guest_text /root/a21585-ls1 | marker_present '132x40'
check $? "a2mux ls summary carries the 132x40 geometry"
guest_text /root/a21595-c2 | marker_present '^80'
check $? "out-of-range client (10x200): COLUMNS falls back to 80"
guest_text /root/a21595-l2 | marker_present '^24'
check $? "out-of-range client (10x200): LINES falls back to 24"
guest_text /root/a21595-s2ls | marker_present 's2'
check $? "a2mux ls lists s2 before kill"
guest_text /root/a21595-kill | marker_present 'P3-KILLRC=0'
check $? "a2mux kill s2 exits 0 [$(guest_text /root/a21595-kill | tr -d '\r\n' | head -c 40)]"
guest_text /root/a21595-s2ls2 | marker_absent 's2'
check $? "a2mux ls has no s2 after kill"
guest_text /root/a21595-s2dir2 | marker_absent 'a2mux-s2'
check $? "kill removed the s2 rendezvous record"
guest_text /root/a21585-detach-out | marker_present 'a2mux pick'
check $? "A2-1611: ^A \" picker overlay rendered"

dump detach /root/a21585-detach 60
dump ls1 /root/a21585-ls1 120
dump redraw /root/a21585-redraw 240
dump ls2 /root/a21585-ls2 120
dump psa /root/a21585-psa 200

# --- fsck + containers ------------------------------------------------------
"$A2M" fsck "$DISK" >"$OUT/a2minix-fsck.log" 2>&1
frc=$?
fout=$(cat "$OUT/a2minix-fsck.log")
if [ $frc = 0 ]; then
    check 0 "a2minix fsck clean after the run"
elif printf '%s' "$fout" | grep -q 'found 1 problem' && printf '%s' "$fout" | grep -q 's_state=0'; then
    check 0 "a2minix fsck: only the honest mounted-volume state after bye"
else
    check 1 "a2minix fsck clean after the run" "rc=$frc $(printf '%s' "$fout" | tail -1)"
fi
if [ -n "$CHECK_ONLY" ]; then
    check 0 "0 MAME boots (check-only)"
else
    [ "$(emu_container_left)" = 0 ]; check $? "0 leftover containers"
fi

echo "== test-a2mux-mame scorecard =="
cat "$SC"
if [ $FAILED = 0 ]; then
    echo "test-a2mux-mame: PASS ($FAILED failures)"
    exit 0
fi
echo "test-a2mux-mame: FAIL ($FAILED)" >&2
exit 1
