#!/usr/bin/env bash
# A2-1928 — 4-Pillar Wozix OS Dogfood & Conformance Gate on the RC4 card.
#
#   scripts/test-os-dogfood.sh [--check-only DIR] [--image IMG] [--strict]
#                              [--frames N] [--secs N] [--no-run] [--self-test] [--emu]
#
# One bounded headless `-nothrottle` MAME boot of a *scratch copy* of the
# RC4 workstation card (scoped container, 0 leftovers), then a HOST-side
# score.  Pillar 1 (VFS invariants), Pillar 2 (coreutils/shell edges) and
# Pillar 4 (mark-window latency with `time -p`) run as staged msh scripts
# under /root/os-dogfood; Pillar 3 (local $C000 console UX through
# mshwrap -> msh.real) is driven by the harness keyboard and proved by
# files the edited command lines write.
#
#   --check-only DIR   re-score a retained run at 0 MAME boots
#   --strict           exit nonzero on any FAIL/SLOW/UNRUN (release gate)
#   --no-run           stage only (0 boots); prints the boot command
#   --emu              required for the live MAME boot (host-safe default)
#   --self-test        HOST-only: run scorer known-good/known-bad fixtures
#                      and the F10 script size checks (0 boots)
#
# A2-1945: Pillar 3 got sim.c-proven key choreography (less/more/ed/evi
# clean exit, F1 reserved-word probe as its own script); Pillar 4 windows
# now close before the `echo ... rc` line and add W15, a `time -p true`
# wrapper calibration (the scorer scores the guest `time -p` real, the true
# command latency, and reports the wrapper separately).
#
# MAME accounting: mame_invocations <= 1 (budget env A21928_FRAMES/SECS).
# No /dev/ttyUSB0, no flashing, no push/PR/tag; the source card is read
# only (mame-smoke stages a copy).
set -uo pipefail
ulimit -c 0  # RLIMIT_CORE=0 (A2-2222): no core dumps from mandatory gates
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
export PYTHONDONTWRITEBYTECODE=1

. "$ROOT/scripts/lib/mame-smoke.sh"

OUT="${A21928_OUT:-$ROOT/build/os-dogfood}"
IMG="${A21928_CARD:-}"
# A2-2803: the key stream schedules A2_KEY_DELAY (5400) + 125400 frames
# of {w:N} waits + A2_POST_FRAMES (4000) = 134800 frames (~2247 s) before
# any key-typing time.  The old 120000-frame / 2100-s defaults stopped MAME
# at 126000 frames, right after `top` was typed, so more/top/ed/evi/ctrlc
# never wrote their proof files (less had already written its).  Match the
# A2-1969/A2-1971 qualified budget: 150000 frames (2500 s) with a 2700-s
# -seconds_to_run cap so the harness exits complete with ~230 s margin.
FRAMES="${A21928_FRAMES:-150000}"
SECS="${A21928_SECS:-2700}"
CONTAINER="${A21928_CONTAINER:-a2-1928-dogfood}"
STRICT=0
NO_RUN=0
SELF_TEST=0
CHECK_ONLY=""
EMU=0
while [ $# -gt 0 ]; do
    case "$1" in
        --check-only) CHECK_ONLY=$2; shift 2 ;;
        --image) IMG=$2; shift 2 ;;
        --strict) STRICT=1; shift ;;
        --no-run) NO_RUN=1; shift ;;
        --self-test) SELF_TEST=1; shift ;;
        --emu) EMU=1; shift ;;
        --frames) FRAMES=$2; shift 2 ;;
        --secs) SECS=$2; shift 2 ;;
        *) echo "usage: $0 [--check-only DIR] [--image IMG] [--strict] [--no-run] [--self-test] [--emu] [--frames N] [--secs N]" >&2; exit 2 ;;
    esac
done
MAME_RUNS=0
FAILED=0
say() { printf '%s\n' "$@"; }
rel() { printf '%s' "${1#$ROOT/}"; }
check() {
    if [ "$1" = 0 ]; then echo "  ok   $2"; else echo "  FAIL $2 ${3:-}"; FAILED=$((FAILED + 1)); fi
}
docker_cleanup() {
    if [[ ${A2_EMU_DIRECT:-0} != 1 ]] && command -v docker >/dev/null 2>&1; then
        docker rm -f "$CONTAINER" >/dev/null 2>&1 || true
    fi
}
cleanup() { docker_cleanup; }

# A2-1945 F10 (from A2-1935): a staged guest script must fit msh's slurp
# limit.  A2-1944 (255 B reads) raised the HOST-modelled ceiling from 2176 B
# to ~3392 B (scripts/check-a21944-slurp-heap.py); A2-1959 lifts the cap to
# 3000 B, leaving ~390 B margin.  Full fix is owner-gated (LC/libmaux).  The
# guard is a function so --self-test can prove it still trips.
SLURP_CAP=3000
stage_script_size() { [ "$2" -le "$SLURP_CAP" ]; }

if ((SELF_TEST)); then
    ok=0
    bad=0
    stage_script_size accept-cap "$SLURP_CAP" && ok=$((ok + 1)) || { echo "  FAIL $SLURP_CAP B refused"; bad=1; }
    if stage_script_size refuse-cap1 $((SLURP_CAP + 1)); then echo "  FAIL $((SLURP_CAP + 1)) B accepted"; bad=1; else ok=$((ok + 1)); fi
    for s in os-dogfood-core.msh os-dogfood-tools.msh os-dogfood-tools2.msh \
             os-dogfood-sys.msh os-dogfood-shell.msh os-dogfood-f1.msh \
             os-dogfood-latency.msh; do
        n=$(grep -v '^[[:space:]]*#' "scripts/$s" | wc -c)
        stage_script_size "$s" "$n" && ok=$((ok + 1)) || { echo "  FAIL $s $n B > $SLURP_CAP (F10)"; bad=1; }
    done
    python3 scripts/os-dogfood-score.py --self-test || bad=1
    if [ "$bad" = 0 ]; then
        echo "test-os-dogfood --self-test: PASS ($ok checks: F10 guard $SLURP_CAP/$((SLURP_CAP + 1)), staged sizes)"
        exit 0
    fi
    echo "test-os-dogfood --self-test: FAIL" >&2
    exit 1
fi

if [ -n "$CHECK_ONLY" ]; then
    OUT=$CHECK_ONLY
fi
OUT=$(realpath -m "$OUT")
case "$OUT" in "$ROOT"/*) ;; *) echo "test-os-dogfood: --out/--check-only must be under \$ROOT" >&2; exit 2 ;; esac

extract() {
    local run="$1" dest="$2" a2m="$3"
    [ -f "$run/disk.hdv" ] || { echo "test-os-dogfood: no booted disk at $run/disk.hdv" >&2; return 1; }
    rm -rf -- "$dest" || return 1
    mkdir -p "$dest" || return 1
    local f
    # guest logs under /root/os-dogfood (a2minix ls prints bare names)
    "$a2m" ls "$run/disk.hdv" /root/os-dogfood 2>/dev/null | while read -r f; do
        [ -n "$f" ] || continue
        case "$f" in */*) continue ;; esac
        "$a2m" cat "$run/disk.hdv" "/root/os-dogfood/$f" > "$dest/$f.raw" 2>/dev/null || { rm -f "$dest/$f.raw"; continue; }
        python3 - "$dest/$f.raw" "$dest/$f" <<'PY'
import sys
d = bytes(b & 0x7f for b in open(sys.argv[1], 'rb').read())
open(sys.argv[2], 'wb').write(d.replace(b'\r\n', b'\n').replace(b'\r', b'\n'))
PY
        rm -f "$dest/$f.raw"
    done
    # Pillar 3 proof files at /root
    for f in p3-typed.txt p3-col0.txt p3-mid.txt p3-eol.txt p3-ctrlu.txt p3-nokill.txt \
             p3-tab.txt p3-wrap.txt p3-hist.txt p3-uptime.txt \
             p3-less.txt p3-more.txt p3-top.txt p3-ed.txt p3-evi.txt p3-ctrlc.txt \
             p3-f1.txt; do
        "$a2m" cat "$run/disk.hdv" "/root/$f" > "$dest/$f.raw" 2>/dev/null || { rm -f "$dest/$f.raw"; continue; }
        python3 - "$dest/$f.raw" "$dest/$f" <<'PY'
import sys
d = bytes(b & 0x7f for b in open(sys.argv[1], 'rb').read())
open(sys.argv[2], 'wb').write(d.replace(b'\r\n', b'\n').replace(b'\r', b'\n'))
PY
        rm -f "$dest/$f.raw"
    done
    "$a2m" cat "$run/disk.hdv" /usr/log/dmesg > "$dest/usr-log-dmesg.raw" 2>/dev/null && \
        python3 - "$dest/usr-log-dmesg.raw" "$dest/usr-log-dmesg" <<'PY' || rm -f "$dest/usr-log-dmesg.raw"
import sys
d = bytes(b & 0x7f for b in open(sys.argv[1], 'rb').read())
open(sys.argv[2], 'wb').write(d.replace(b'\r\n', b'\n').replace(b'\r', b'\n'))
PY
    rm -f "$dest/usr-log-dmesg.raw"
    return 0
}

if [ -z "$CHECK_ONLY" ]; then
    say "== stage: tools, ROMs, scratch card (HOST, 0 boots) =="
    mame_smoke_init "$OUT" || exit 1
    # shellcheck disable=SC1090
    [ -x build/tools/a2minix ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" \
        go build -buildvcs=false -o build/tools/a2minix ./cmd/a2minix || { echo "no a2minix" >&2; exit 1; }
    A2M="$ROOT/build/tools/a2minix"
    MK="$OUT/mkmark.bin"
    [ -x sdk/maux/bin/mos-maux-clang ] || { echo "test-os-dogfood: no maux SDK; run 'make maux-sdk' first" >&2; exit 1; }
    MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Oz -o "$MK" tests/prof/mkmark.c || { echo "no mkmark" >&2; exit 1; }
    say "  mkmark $(stat -c %s "$MK") B"
    if [ -z "$IMG" ]; then
        for c in "$ROOT/build/disks/maux-direct-workstation.hdv" \
                 "$(dirname "$ROOT")/a2-1860/build/disks/maux-direct-workstation.hdv" \
                 "$HOME/wozix/worktrees/a2-1860/build/disks/maux-direct-workstation.hdv"; do
            [ -f "$c" ] && { IMG="$c"; break; }
        done
    fi
    [ -n "$IMG" ] && [ -f "$IMG" ] || { echo "test-os-dogfood: no card (--image or A21928_CARD)" >&2; exit 1; }
    say "  source card: $IMG ($(sha256sum "$IMG" | cut -c1-16)…)"
    STAGED="$OUT/boot/card-staged.hdv"
    cp "$IMG" "$STAGED" || exit 1
    "$A2M" put "$STAGED" "$MK" /bin/mkmark --mode 0755 --uid 0 --gid 2048 >/dev/null || exit 1
    # A2-1457: capture first -- a2minix | grep -q under pipefail turns an
    # early match into a SIGPIPE failure.
    mkstat=$("$A2M" stat "$STAGED" /bin/mkmark)
    case "$mkstat" in *'aux: $0800'*) ;; *) echo "  /bin/mkmark lost its load address" >&2; exit 1 ;; esac
    for s in os-dogfood-core.msh os-dogfood-tools.msh os-dogfood-tools2.msh os-dogfood-sys.msh os-dogfood-shell.msh os-dogfood-f1.msh os-dogfood-latency.msh; do
        grep -v '^[[:space:]]*#' "scripts/$s" > "$OUT/$s.staged"
        sb=$(stat -c %s "$OUT/$s.staged")
        stage_script_size "$s" "$sb" || { echo "test-os-dogfood: $s is $sb B after comment strip (F10: >$SLURP_CAP B cap; msh slurp ceiling ~3.4 KB, A2-1959)" >&2; exit 1; }
        "$A2M" put "$STAGED" "$OUT/$s.staged" "/root/$s" --mode 0755 >/dev/null || exit 1
        "$A2M" cat "$STAGED" "/root/$s" > "$OUT/$s.check" || exit 1
        cmp -s "$OUT/$s.staged" "$OUT/$s.check" || { echo "  staged $s differs" >&2; exit 1; }
        say "  staged /root/$s ($sb B)"
    done
    # A2-1945 F9: ed and evi open real files, so their quit path is what the
    # key choreography proves (a missing file is a different code path).
    printf 'seed line\n' > "$OUT/p3-edit.txt"
    printf 'vi seed\n' > "$OUT/p3-vi.txt"
    "$A2M" put "$STAGED" "$OUT/p3-edit.txt" /root/p3-edit.txt --mode 0644 >/dev/null || exit 1
    "$A2M" put "$STAGED" "$OUT/p3-vi.txt" /root/p3-vi.txt --mode 0644 >/dev/null || exit 1
    say "  staged /root/p3-edit.txt, /root/p3-vi.txt (F9)"
    # Stage the interactive key stream (Pillar 3) + the script runs.
    K=$'\r\r{w:1200}'
    K+=$'echo p3-typed > /root/p3-typed.txt\r{w:600}'
    K+=$'lsslotx{k:delete} > /root/p3-eol.txt\r{w:600}'
    K+=$'{k:delete}{k:delete}echo p3-col0 > /root/p3-col0.txt\r{w:600}'
    K+=$'lsslotX > /root/p3-mid.txt{k:ctrl-a}{k:right}{k:right}{k:right}{k:right}{k:right}{k:right}{k:right}{k:delete}\r{w:600}'
    K+=$'echo p3-hist >> /root/p3-hist.txt\r{w:600}'
    K+=$'{k:up}\r{w:600}'
    K+=$'echo p3-kill-me > /root/p3-nokill.txt{k:opt-u}echo p3-ctrlu > /root/p3-ctrlu.txt\r{w:600}'
    K+=$'lssl\t > /root/p3-tab.txt\r{w:600}'
    K+=$'echo 012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789 > /root/p3-wrap.txt\r{w:600}'
    K+=$'uptime > /root/p3-uptime.txt\r{w:600}'
    K+=$'msh /root/os-dogfood-core.msh\r{w:15000}'
    K+=$'msh /root/os-dogfood-tools.msh\r{w:15000}'
    K+=$'msh /root/os-dogfood-tools2.msh\r{w:9000}'
    K+=$'msh /root/os-dogfood-sys.msh\r{w:15000}'
    K+=$'msh /root/os-dogfood-shell.msh\r{w:9000}'
    # A2-1945 F1: its own script, so a reserved-word regression cannot abort
    # Pillar 2; the probe writes /root/p3-f1.txt only when msh survives.
    K+=$'msh /root/os-dogfood-f1.msh\r{w:3000}'
    # A2-1969: the latency script needs ~600 s of emulated time (its own
    # W0..W15 waits plus the ~120 s du walk); the old 500 s wait let the
    # shell still be running it when the F9 tool block was typed, so the
    # whole interactive sequence sat in the console type-ahead and chunks
    # were lost (boot 1: less; boot 2: ed/evi).  700 s leaves ~100 s idle.
    K+=$'msh /root/os-dogfood-latency.msh\r{w:42000}'
    # A2-1945 F9 (proven in sim.c, 0 boots): less and ed need the full
    # spawn+load window (1800 frames) before the quit key; `more` auto-exits
    # at EOF, so its old `q` was typed into the shell and corrupted the proof
    # line; `ed` reads a line, so `Q` needs the Return.
    # A2-1969: the proof is part of the SAME shell line (`cmd; echo proof`)
    # instead of a separately typed line.  In the A2-1969 MAME boot less's
    # tty read-ahead swallowed the buffered proof line when it exited on `q`
    # (the latency script before it overran its frame wait, so `q` and the
    # proof line were both queued when less first read); with the echo inside
    # the shell's own line it cannot be eaten -- only the quit key is stdin.
    K+=$'less /etc/profile; echo p3-after-less > /root/p3-less.txt\r{w:1800}q{w:600}'
    K+=$'more /etc/profile; echo p3-after-more > /root/p3-more.txt\r{w:1800}'
    K+=$'top; echo p3-after-top > /root/p3-top.txt\r{w:600}q{w:600}'
    K+=$'ed /root/p3-edit.txt; echo p3-after-ed > /root/p3-ed.txt\r{w:1800}Q\r{w:600}'
    K+=$'evi /root/p3-vi.txt; echo p3-after-evi > /root/p3-evi.txt\r{w:600}:q!\r{w:600}'
    K+=$'{k:ctrl-c}{w:600}echo p3-after-ctrlc > /root/p3-ctrlc.txt\r{w:600}'
    printf '%s' "$K" > "$OUT/keys.txt"
    if ((NO_RUN)); then
        say "  --no-run: staged; boot command:"
        say "    scripts/emu-run.sh -n $CONTAINER -i $(rel "$STAGED") -o $(rel "$OUT/boot/run") -p target -d apple2ee \\"
        say "      -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=5400 -e A2_POST_FRAMES=4000 -k \"\$(cat $(rel "$OUT/keys.txt"))\""
        exit 0
    fi
    if ((!EMU)); then
        echo "test-os-dogfood: the MAME boot needs --emu (or use --no-run/--check-only/--self-test)" >&2
        exit 2
    fi
    trap cleanup EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
    say "== run: 1 boot (container $CONTAINER, frames $FRAMES, secs $SECS) =="
    docker_cleanup
    MAME_RUNS=1
    scripts/emu-run.sh -n "$CONTAINER" -i "$STAGED" -o "$OUT/boot/run" -p target -d apple2ee \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=5400 -e A2_POST_FRAMES=4000 \
        -k "$K" > "$OUT/boot/emu.log" 2>&1
    rc=$?
    docker_cleanup
    say "  emu-run rc=$rc -> $OUT/boot/run/result.json"
    check $rc "MAME boot completed"
    ((rc == 0)) || exit "$rc"
    complete=$(python3 -I -B -c 'import json,sys; d=json.load(open(sys.argv[1])); print("true" if d.get("complete") is True else "false")' "$OUT/boot/run/result.json" 2>/dev/null || echo missing)
    check "$([ "$complete" = true ] && echo 0 || echo 1)" "MAME boot complete (result.json complete=$complete)"
    [ "$complete" = true ] || exit 1
    extract "$OUT/boot/run" "$OUT/extract" "$A2M" || exit 1
else
    MAME_RUNS=0
    A2M="$ROOT/build/tools/a2minix"
    [ -x "$A2M" ] || { echo "test-os-dogfood: --check-only needs build/tools/a2minix" >&2; exit 1; }
    extract "$OUT/boot/run" "$OUT/extract" "$A2M" || exit 1
fi

say "== score =="
STRICT_ARG=()
# A2-2339: strict fails on XFAIL unless the exact issue is allowed here;
# past-baseline deterioration still FAILs (allowance cannot conceal it).
((STRICT)) && STRICT_ARG=(--strict --allow-xfail A2-2085)
python3 scripts/os-dogfood-score.py --run "$OUT/boot/run" --extract "$OUT/extract" --out "$OUT" "${STRICT_ARG[@]}"
src=$?
echo "test-os-dogfood: MAME boots=$MAME_RUNS rc=$src (strict=$STRICT)"
exit "$src"
