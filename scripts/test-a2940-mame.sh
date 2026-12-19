#!/usr/bin/env bash
# test-a2940-mame.sh -- A2-940 boot 1: `nodrv=nsc` boot opt-out, msh line
# editing, and a bounded hardening soak on the unified a2-934 card
# (build/disks/maux-direct-workstation.hdv ab4f1606...).
#
# One MAME boot does three things at the live console:
#
#   1. the a2boot menu's `o` (options) path: a spaced key burst opens the
#      menu (the countdown is 3 s wide and early; unknown keys are ignored),
#      `o` opens the editor (the card has no /boot/cmdline, so it starts
#      empty), `nodrv=nsc` + Return accepts, `1` boots /boot/maux.  The
#      opt-out is observable in /var/log/dmesg as `[ OK ] Driver nsc: off`
#      (m_off in direct.s: the loader logs a skipped driver), with no
#      `no clock found` line and no [FAIL].
#   2. the msh line editor, with the key choreography proven by A2-923
#      (a2-915's harness): history Up, Left/Right, mid-line insert, $0B
#      (OPTION+K), the DELETE key, OPTION+H, ^A/^E, OPTION+U, Home/End in
#      ESC[H, ESC[1~ and ESCOH forms, forward Delete ESC[3~, an unknown
#      CSI/SS3 swallowed, and the LC udm/sdm arithmetic -- each step's output
#      is its own marker.
#   3. a bounded soak: A2-926's phase A (nested msh levels 1-3, `msh -c` exit
#      codes, env/PATH/HOME, baseline free/ps/df) then the bounded churn
#      (10 files, 3 cksum oracles, rename/copy/cmp/rm -rf) then phase D (the
#      bank-59 soft-stack dump and the kstat telemetry).
#
# The run ends with sync + shutdown; fsck.minix -f, a2minix fsck, block 0 and
# the container count are checked host-side.  Boot 2 (a2xterm over a2netgw) is
# scripts/test-a2xterm-mame.sh --image ... --pin ... in the same worktree.
#
# usage: test-a2940-mame.sh [--stage-only] [--check-only] [--out DIR]
#          [--image PATH] [--pin SHA]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG="$ROOT/build/disks/maux-direct-workstation.hdv"
PIN=ab4f16062f5c4a66962c0efd2ec77d54d6dc9d90d9d157b7afaadd129279d23f
OUT="$ROOT/build/a2940-mame"
STAGE=0
CHECK_ONLY=0
while [ $# -gt 0 ]; do
    case "$1" in
        --stage-only) STAGE=1; shift ;;
        --check-only) CHECK_ONLY=1; shift ;;
        --out) OUT=$2; shift 2 ;;
        --image) IMG=$2; shift 2 ;;
        --pin) PIN=$2; shift 2 ;;
        *) echo "usage: $0 [--stage-only] [--check-only] [--out DIR] [--image PATH] [--pin SHA]" >&2; exit 2 ;;
    esac
done
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a2940-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2M="$OUT/tools/a2minix"
A2SCREEN_FONT=""
PRESTAGE="$OUT/card-a2934-prestage.hdv"   # pristine copy of the built card
CARD="$OUT/card-a2940-staged.hdv"         # the copy the run actually uses
FAILED=0
MAME_RUNS=0
PEER_PID=""

cleanup() {
    [ -n "$PEER_PID" ] && kill "$PEER_PID" 2>/dev/null || true
    emu_container_cleanup
    sleep 0.3
}
trap cleanup EXIT INT TERM

say() { printf '%s\n' "$@"; }

pick_port() { # pick_port LOW HIGH
    local p
    for _ in $(seq 1 40); do
        p=$(( $1 + RANDOM % ($2 - $1) ))
        if python3 -c "import socket,sys
s=socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
try:
    s.bind(('127.0.0.1', $p))
except OSError:
    sys.exit(1)
finally:
    s.close()" 2>/dev/null; then
            printf '%s\n' "$p"
            return 0
        fi
    done
    return 1
}

stage() {
    say "== stage: card pin, msh identity, scripts, host self-test =="
    [ -f "$IMG" ] || { echo "test-a2940-mame: no card at $IMG" >&2; exit 1; }
    local sha
    sha=$(sha256sum "$IMG" | cut -d' ' -f1)
    say "  card: $(stat -c %s "$IMG") B sha256 $sha"
    if [ -n "$PIN" ]; then
        [ "$sha" = "$PIN" ] || { echo "  card pin FAIL (expected $PIN)"; exit 1; }
        say "  card pin PASS"
    fi

    local src=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { src=$c; break; }
    done
    [ -n "$src" ] || { echo "test-a2940-mame: no MAME ROMs" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools" "$ROOT/build/tmp" "$ROOT/build/gocache"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    export MAME_ROMPATH="build/a2940-mame/roms/mame;build/a2940-mame/roms/sliproms"
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    say "  roms staged at $OUT/roms; a2screen + a2minix ready"

    # the card's msh is this tree's build, or the line-edit run qualifies
    # something else; the /bin count is the C11 lsx oracle
    local a b
    a=$(sha256sum "build/bin/maux-llvm/msh.bin" | cut -d' ' -f1)
    b=$("$A2M" cat "$IMG" /bin/msh 2>/dev/null | sha256sum | cut -d' ' -f1)
    [ "$a" = "$b" ] || { echo "  /bin/msh on the card is not build/bin/maux-llvm/msh.bin"; exit 1; }
    local n
    n=$("$A2M" ls "$IMG" /bin | tr ' ' '\n' | grep -c .)
    say "  card /bin/msh matches the build; /bin has $n entries"
    printf '%s\n' "$n" > "$OUT/bin-count.txt"

    # the pristine copy is the pin of record; the run uses a second copy that
    # only ever differs from it by the staged /root scripts
    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    local f
    for f in soak-a2925.msh soak-a2925-n1.msh soak-a2925-n2.msh soak-a2925-n3.msh \
             soak-a2925-p4.msh a2940-churn.msh; do
        "$A2M" put "$CARD" "scripts/$f" "/root/$f" --mode 0755 >/dev/null
    done
    say "  staged /root/soak-a2925{,-n1..3,-p4}.msh + /root/a2940-churn.msh"
    "$A2M" cat "$CARD" /root/a2940-churn.msh | grep -q 'CHURN-DONE' || { echo "  staged churn not readable"; exit 1; }
    "$A2M" cat "$CARD" /root/soak-a2925.msh | grep -q 'SOAK-BEGIN' || { echo "  staged phase A not readable"; exit 1; }
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"

    say "== stage: host self-test (0 MAME boots) =="
    python3 -I -B scripts/test_check_a2940_captures.py | tail -1
}

# The workload.  The countdown burst (any key opens the menu; the menu ignores
# unknown keys) covers the 3-second window wherever it falls; then the menu's
# `o` opens the options editor, `nodrv=nsc` + Return accepts, `1` boots maux.
# The line-edit keys are A2-923's proven choreography (C1..C11); the soak runs
# after them as its own console commands, so msh has reaped each phase's
# children before the next.
build_keys() {
    local k="" i
    k+=$'x'
    for i in $(seq 1 44); do k+=$'{w:20}x'; done
    k+=$'{w:20}o'
    k+=$'{w:20}nodrv=nsc\r'
    k+=$'{w:20}1'
    k+=$'{w:6000}'                       # the kernel load and the Minix boot
    # C1 history, the //e Up arrow, Left/Right, mid-line insert
    k+=$'echo \'AB923\'\r{w:900}'
    k+=$'echo \'CD923\'\r{w:900}'
    k+=$'{k:up}{k:left}{k:left}{k:left}{k:left}X{k:right}{k:right}Y{w:700}\r{w:1000}'
    # C2 raw $0B (OPTION+K) up; DELETE ($7F) and OPTION+H ($08) delete
    k+=$'{k:opt-k}{k:left}{k:delete}{k:left}{k:left}{k:opt-h}{w:700}\r{w:1000}'
    # C3 ^A and ^E
    k+=$'ho \'CT923\'{k:ctrl-a}ec{k:ctrl-e}Y{w:700}\r{w:1000}'
    # C4 ^U kills the line (OPTION+U)
    k+=$'echo \'KILL923\'{k:opt-u}{w:700}echo \'AFTERU\'\r{w:1000}'
    # C5 Home/End as ESC [ H / ESC [ F
    k+=$'ho \'HM923\'\x1b[Hec\x1b[FZ{w:700}\r{w:1000}'
    # C6 Home/End as ESC [ 1 ~ / ESC [ 4 ~
    k+=$'ho \'SS923\'\x1b[1~ec\x1b[4~W{w:700}\r{w:1000}'
    # C7 Home/End as ESC O H / ESC O F
    k+=$'ho \'SSO923\'\x1bOHec\x1bOFW{w:700}\r{w:1000}'
    # C8 forward Delete ESC [ 3 ~
    k+=$'echo \'DLQ923\'{k:left}{k:left}{k:left}{k:left}{k:left}\x1b[3~{w:700}\r{w:1000}'
    # C9 unknown CSI/SS3 swallowed whole
    k+=$'echo \'SW923\'\x1b[2~\x1b[5~\x1bOP\x1b[15~{w:700}\r{w:1000}'
    # C10 LC udm/sdm arithmetic, every sign combination
    k+=$'echo $((7 / 2)) $((7 % 2)) $((-7 / 2)) $((-7 % 2))\r{w:900}'
    k+=$'echo $((12345 / 100)) $((12345 % 100))\r{w:900}'
    k+=$'echo $((32767 / 1)) $((-32768 / 1)) $((255 % 16))\r{w:900}'
    k+=$'echo RC=$?\r{w:900}'
    # C11 the shell's own number formatting and the /bin count
    k+=$'ps\r{w:1500}'
    k+=$'free\r{w:1500}'
    k+=$'df\r{w:1500}'
    k+=$'lsx /bin | wc -l\r{w:2500}'
    # the soak: phase A, the churn, phase D
    k+=$'echo DRV-LINE=$(dmesg | grep Driver)\r{w:1200}'
    k+=$'msh /root/soak-a2925.msh\r{w:9000}'
    k+=$'msh /root/a2940-churn.msh\r{w:4000}'
    k+=$'msh /root/soak-a2925-p4.msh\r{w:3500}'
    # sync first, then halt (shutdown prints before it flushes)
    k+=$'sync\r{w:1000}'
    k+=$'shutdown\r{w:2000}'
    printf '%s' "$k"
}

run() {
    local dir="$OUT/run" cname emu i frame=0 port
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    mkdir -p "$dir"
    # the `live' profile wires the SSC to this peer; nothing here uses the
    # serial line, the listener only has to exist (else MAME rc=4)
    port=$(pick_port 25000 26000) || { echo "no free peer port" >&2; exit 1; }
    python3 - "$port" >"$OUT/peer.log" 2>&1 <<'PY' &
import socket, sys
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", int(sys.argv[1]))); s.listen(1)
c, _ = s.accept()
while True:
    if not c.recv(4096):
        break
PY
    PEER_PID=$!
    sleep 0.5
    kill -0 "$PEER_PID" 2>/dev/null || { echo "test-a2940-mame: the SSC peer exited" >&2; exit 1; }

    local keys; keys=$(build_keys)
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" -o "$dir" -p live
               -N host -P "$port" -d apple2ee -t 1000 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=240 -e A2_LIVE=1 -e A2_SSC_IRQ=on
               -e "A2_KEYS=$keys")
    say "== run: one boot, nodrv=nsc + line edit + soak =="
    printf 'MAME_ROMPATH=%q %q' "$MAME_ROMPATH" "${cmd[0]}" >"$OUT/run.cmd.txt"
    printf ' %q' "${cmd[@]:1}" >>"$OUT/run.cmd.txt"; printf '\n' >>"$OUT/run.cmd.txt"
    "${cmd[@]}" >"$OUT/run.emu.log" 2>&1 &
    emu=$!
    MAME_RUNS=$((MAME_RUNS + 1))
    i=0
    while [ ! -d "$dir/cfg" ] && kill -0 "$emu" 2>/dev/null; do
        sleep 0.1; i=$((i + 1)); [ "$i" -gt 900 ] && break
    done
    cp "$OUT/run.cmd.txt" "$dir/cmd.txt"
    mkdir -p "$dir/ctl" "$dir/snaps"
    : >"$dir/transcript.txt"; : >"$dir/timing.log"; : >"$dir/markers.log"
    local start pc_same=0 last_pc="" why="" seen=0
    start=$(date +%s)
    while kill -0 "$emu" 2>/dev/null; do
        if [ $(( $(date +%s) - start )) -gt 1500 ]; then why="wall cap"; break; fi
        mkdir -p "$dir/ctl" "$dir/snaps"
        touch "$dir/ctl/snap"
        i=0
        while [ ! -f "$dir/ctl/snap.done" ] && [ "$i" -lt 300 ]; do sleep 0.05; i=$((i + 1)); done
        [ -f "$dir/ctl/snap.done" ] || continue
        rm -f "$dir/ctl/snap.done"
        local png base mfr emu_t wall pcv
        for png in $(ls -t "$dir"/*.png 2>/dev/null || true); do
            frame=$((frame + 1))
            base="$dir/snaps/$(printf '%05d' "$frame")"
            mv "$png" "$base.png"
            "$A2SCREEN" -font "$A2SCREEN_FONT" "$base.png" >"$base.txt" 2>/dev/null || true
            cat "$base.txt" >>"$dir/transcript.txt"
            emu_t=""; mfr=""; pcv=""
            if [ -f "$dir/result.json" ]; then
                emu_t=$(sed -n 's/.*"emu_time": *\([0-9.]*\).*/\1/p' "$dir/result.json" | head -1)
                mfr=$(sed -n 's/.*"frames": *\([0-9]*\).*/\1/p' "$dir/result.json" | head -1)
                pcv=$(sed -n 's/.*"pc": *\([0-9]*\).*/\1/p' "$dir/result.json" | head -1)
            fi
            wall=$(date +%s.%N)
            printf '%05d %s %s %s %s\n' "$frame" "${mfr:-0}" "${emu_t:-0}" "$wall" "${pcv:-0}" >>"$dir/timing.log"
            grep -qE '^System halted -- it is safe to reset\.$' "$base.txt" && { seen=1; why="halt seen"; }
            if [ -n "$pcv" ] && [ "$pcv" = "$last_pc" ]; then pc_same=$((pc_same + 1)); else pc_same=0; fi
            last_pc=$pcv
            if [ -n "$pcv" ] && [ "$pc_same" -ge 1200 ]; then why="PC static at 0x$pcv"; break; fi
        done
        [ "$seen" = 1 ] && break
    done
    rm -f "$dir/ctl/snap.done"
    touch "$dir/ctl/exit" 2>/dev/null || true
    wait "$emu" 2>/dev/null || true
    kill "$PEER_PID" 2>/dev/null || true; PEER_PID=""
    sleep 0.3
    printf 'frames=%d why=%s\n' "$frame" "${why:-time budget}" >"$dir/summary.txt"
    if [ -f "$dir/disk.hdv" ]; then
        "$A2M" cat "$dir/disk.hdv" /root/stack59.txt >"$dir/stack59.txt" 2>/dev/null || true
        "$A2M" cat "$dir/disk.hdv" /var/log/dmesg >"$dir/guest-dmesg.txt" 2>/dev/null || true
    fi
    say "  run: $frame captures, why=${why:-time budget}"
}

postrun() {
    local dir="$OUT/run"
    say "== post-run integrity (HOST, 0 boots) =="
    : > "$dir/postrun.txt"
    local rc
    if [ -f "$dir/disk.hdv" ] && command -v fsck.minix >/dev/null; then
        set +e
        fsck.minix -f "$dir/disk.hdv" >"$dir/fsck.minix.log" 2>&1
        rc=$?
        set -e
        echo "fsck.minix rc $rc" >>"$dir/postrun.txt"
    else
        echo "fsck.minix rc skipped" >>"$dir/postrun.txt"
    fi
    if [ -f "$dir/disk.hdv" ]; then
        set +e
        "$A2M" fsck "$dir/disk.hdv" >"$dir/a2minix-fsck.log" 2>&1
        rc=$?
        set -e
        echo "a2minix fsck rc $rc" >>"$dir/postrun.txt"
        if [ -f "$PRESTAGE" ]; then
            local b0 b1
            b0=$(dd if="$PRESTAGE" bs=512 count=1 status=none | sha256sum | cut -d' ' -f1)
            b1=$(dd if="$dir/disk.hdv" bs=512 count=1 status=none | sha256sum | cut -d' ' -f1)
            if [ "$b0" = "$b1" ]; then echo "block0 identical" >>"$dir/postrun.txt"
            else echo "block0 CHANGED $b0 -> $b1" >>"$dir/postrun.txt"; fi
        fi
        say "  postrun   $(sha256sum "$dir/disk.hdv" | cut -d' ' -f1)"
    fi
    cat "$dir/postrun.txt"
    say "  containers left from this run: $(emu_container_left)"
}

score() {
    local dir="$OUT/run"
    say "== checks =="
    if [ ! -f "$dir/summary.txt" ]; then
        say "  FAIL no run under $dir"; FAILED=1; return
    fi
    set +e
    python3 "$ROOT/scripts/check-a2940-captures.py" "$dir" --bin-count "$(cat "$OUT/bin-count.txt")" 2>&1 | tee "$dir/check.log"
    local rc=${PIPESTATUS[0]}
    set -e
    [ "$rc" = 0 ] || FAILED=1
}

if [ "$CHECK_ONLY" = 1 ]; then
    say "== check-only: re-running the checks on $OUT/run (0 MAME boots) =="
    A2M="$OUT/tools/a2minix"
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    [ -f "$PRESTAGE" ] || { say "  FAIL no pristine copy at $PRESTAGE"; exit 1; }
    [ -f "$OUT/bin-count.txt" ] || printf '184\n' > "$OUT/bin-count.txt"
    postrun
    score
    say "== MAME runs: 0 (--check-only) =="
    [ "$FAILED" = 0 ] && say "test-a2940-mame: PASS" || say "test-a2940-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-a2940-mame: --stage-only PASS"
    exit 0
fi
run
postrun
score
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-a2940-mame: PASS" || say "test-a2940-mame: FAIL"
[ "$FAILED" = 0 ]
