#!/usr/bin/env bash
# test-a2941-mame.sh -- A2-941: the A2-940 boot-3 flow with clean pacing.
#
# A2-940's boot 3 was NOT a reboot loop: all 49 `loading /boot/maux... ok`
# lines are consecutive screen-scrape repetitions of the one boot banner (19
# lines apart, no gaps), and there is exactly one `System halted`.  The one
# real defect was pacing: the harness typed `msh /root/a2xterm-a2921.msh`
# while the tail script still ran, and the typed echo overwrote CHURN-LEFT's
# start on the glass.  This harness types exactly ONE command:
#
#   /root/a2941-run.msh   the split churn (create/cksum/cmp ->
#                         CHURN-CREATE-DONE, then rm -rf ->
#                         CHURN-RM-BEGIN/RM-DONE), the bank-59 stack dump,
#                         the kstat telemetry, the nested A2-921 a2xterm
#                         script (the host mock X11 server types into it), and
#                         then sync + shutdown -- all inside the script, so
#                         nothing can race it.
#
# The harness also counts boot banners by their rising edge across captures
# and writes `boots=N` into summary.txt; the checker requires N == 1.
# Checks: scripts/check-a2940-captures.py --mode tail (the split markers, the
# churn cksums, the stack depth against the A2-906 800-byte gate, the boot
# count, the halt and the closure) and scripts/check-a2921-captures.py (the
# X11 session), plus fsck.minix -f, a2minix fsck, block 0 and the containers.
#
# usage: test-a2941-mame.sh [--stage-only] [--check-only] [--out DIR]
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
OUT="$ROOT/build/a2941-mame"
MOCK="$ROOT/scripts/a2xterm-mock-x11.py"
CHECK21="$ROOT/scripts/check-a2921-captures.py"
TEE="$ROOT/scripts/a2xterm-serial-tee.py"
GUEST="$ROOT/scripts/a2xterm-a2921.msh"
GUEST_NAME=a2xterm-a2921.msh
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
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a2941-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2M="$OUT/tools/a2minix"
A2GW="$OUT/tools/a2netgw"
A2SCREEN_FONT=""
PRESTAGE="$OUT/card-a2934-prestage.hdv"
CARD="$OUT/card-a2941-staged.hdv"
STAGED="$OUT/$GUEST_NAME"
RUN="$OUT/run"
FAILED=0
MAME_RUNS=0
MOCK_PID=""; GW_PID=""; TEE_PID=""

cleanup() {
    [ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null || true
    [ -n "$GW_PID" ] && kill "$GW_PID" 2>/dev/null || true
    [ -n "$TEE_PID" ] && kill "$TEE_PID" 2>/dev/null || true
    emu_container_cleanup
    sleep 0.3
}
trap cleanup EXIT INT TERM

say() { printf '%s\n' "$@"; }

pick_port() {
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
    say "== stage: card pin, ROMs, tools, guest scripts =="
    [ -f "$IMG" ] || { echo "test-a2941-mame: no card at $IMG" >&2; exit 1; }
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
    [ -n "$src" ] || { echo "test-a2941-mame: no MAME ROMs" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools" "$ROOT/build/tmp" "$ROOT/build/gocache"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    export MAME_ROMPATH="build/a2941-mame/roms/mame;build/a2941-mame/roms/sliproms"
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    [ -x "$A2GW" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2GW" ./cmd/a2netgw
    say "  roms staged at $OUT/roms; a2screen + a2minix + a2netgw ready"

    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    XDISP=$(( 60 + RANDOM % 30 ))
    sed -e "s/@XDISP@/$XDISP/g" "$GUEST" > "$STAGED"
    "$A2M" put "$CARD" scripts/a2941-run.msh /root/a2941-run.msh --mode 0755 >/dev/null
    "$A2M" put "$CARD" "$STAGED" "/root/$GUEST_NAME" --mode 0755 >/dev/null
    say "  guest scripts: /root/a2941-run.msh + /root/$GUEST_NAME (display $XDISP)"
    "$A2M" cat "$CARD" /root/a2941-run.msh | grep -q 'TAIL-DONE' || { echo "  staged run script not readable"; exit 1; }
    "$A2M" cat "$CARD" "/root/$GUEST_NAME" | cmp - "$STAGED" || { echo "  staged xterm script differs"; exit 1; }
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"
}

# A2_KEY_DELAY (4300 frames ~ 72 s) is before the `msh$' prompt, so the one
# command waits in the ring and is read the moment msh is live.  Everything
# else -- the churn, the rm -rf, the stack, the telemetry, the a2xterm
# session and the shutdown -- happens inside /root/a2941-run.msh, so no key
# is ever typed while a script runs.
build_keys() {
    local k=""
    k+=$'\r{w:300}\r{w:300}'
    k+=$'msh /root/a2941-run.msh\r'
    printf '%s' "$k"
}

run() {
    local dir="$RUN" cname emu i frame=0 gwport teepx mockpx
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    mkdir -p "$dir"
    mockpx=$((6000 + XDISP))
    gwport=$(pick_port 20000 22000) || { echo "no free gateway port" >&2; exit 1; }
    teepx=$((gwport + 1))
    rm -f "$OUT/mock-x11.json" "$OUT/netgw.log" "$OUT/tee.log"
    say "== run: 1 boot; mock X11 127.0.0.1:$mockpx; tee $teepx -> a2netgw $gwport =="
    python3 "$MOCK" --listen "127.0.0.1:$mockpx" --log "$OUT/mock-x11.json" \
        --type0 'echo A2921-X11-OK' --type1 'exit' --expect A2921-X11-OK \
        --timeout 1500 >"$OUT/mock-x11.log" 2>&1 &
    MOCK_PID=$!
    "$A2GW" -v -listen "127.0.0.1:$gwport" -allow "127.0.0.1/32:$mockpx" \
        >"$OUT/netgw.log" 2>&1 &
    GW_PID=$!
    sleep 0.5
    kill -0 "$MOCK_PID" 2>/dev/null || { echo "test-a2941-mame: mock X11 exited" >&2; exit 1; }
    kill -0 "$GW_PID" 2>/dev/null || { echo "test-a2941-mame: a2netgw exited" >&2; exit 1; }
    python3 "$TEE" --listen "$teepx" --to "127.0.0.1:$gwport" --log "$OUT/tee.log" \
        >"$OUT/tee.out" 2>&1 &
    TEE_PID=$!
    sleep 0.5
    kill -0 "$TEE_PID" 2>/dev/null || { echo "test-a2941-mame: serial tee exited" >&2; exit 1; }

    local keys; keys=$(build_keys)
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" -o "$dir" -p live
               -N host -P "$teepx" -d apple2ee -t 1000 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=4300 -e A2_LIVE=1 -e A2_SSC_IRQ=on
               -e A2_SSC_FOLLOW_BAUD=2 -e A2_SSC_FLOW=2:rts
               -e "A2_KEYS=$keys")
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
    : >"$dir/transcript.txt"; : >"$dir/timing.log"
    local start why="" seen=0 boots=0 prev_boot=0
    start=$(date +%s)
    while kill -0 "$emu" 2>/dev/null; do
        if [ $(( $(date +%s) - start )) -gt 1500 ]; then why="wall cap"; break; fi
        mkdir -p "$dir/ctl" "$dir/snaps"
        touch "$dir/ctl/snap"
        i=0
        while [ ! -f "$dir/ctl/snap.done" ] && [ "$i" -lt 300 ]; do sleep 0.05; i=$((i + 1)); done
        [ -f "$dir/ctl/snap.done" ] || continue
        rm -f "$dir/ctl/snap.done"
        local png base
        for png in $(ls -t "$dir"/*.png 2>/dev/null || true); do
            frame=$((frame + 1))
            base="$dir/snaps/$(printf '%05d' "$frame")"
            mv "$png" "$base.png"
            "$A2SCREEN" -font "$A2SCREEN_FONT" "$base.png" >"$base.txt" 2>/dev/null || true
            cat "$base.txt" >>"$dir/transcript.txt"
            # a boot banner counts once: its rising edge across captures
            local boot_now=0
            grep -q 'loading /boot/maux' "$base.txt" && boot_now=1
            if [ "$boot_now" = 1 ] && [ "$prev_boot" = 0 ]; then boots=$((boots + 1)); fi
            prev_boot=$boot_now
            grep -qE '^System halted -- it is safe to reset\.$' "$base.txt" && { seen=1; why="halt seen"; }
        done
        [ "$seen" = 1 ] && break
    done
    rm -f "$dir/ctl/snap.done"
    touch "$dir/ctl/exit" 2>/dev/null || true
    wait "$emu" 2>/dev/null || true
    kill "$MOCK_PID" 2>/dev/null || true; MOCK_PID=""
    kill "$TEE_PID" 2>/dev/null || true; TEE_PID=""
    kill "$GW_PID" 2>/dev/null || true; GW_PID=""
    sleep 0.3
    printf 'frames=%d why=%s boots=%d\n' "$frame" "${why:-time budget}" "$boots" >"$dir/summary.txt"
    for f in mock-x11.json netgw.log tee.log; do
        cp "$OUT/$f" "$dir/$f" 2>/dev/null || true
    done
    if [ -f "$dir/disk.hdv" ]; then
        "$A2M" cat "$dir/disk.hdv" /root/a2941-stack.txt >"$dir/stack59.txt" 2>/dev/null || true
    fi
    say "  run: $frame captures, why=${why:-time budget}, boots=$boots"
}

postrun() {
    local dir="$RUN"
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
    local dir="$RUN"
    say "== checks =="
    if [ ! -f "$dir/summary.txt" ]; then
        say "  FAIL no run under $dir"; FAILED=1; return
    fi
    set +e
    python3 "$ROOT/scripts/check-a2940-captures.py" "$dir" --mode tail 2>&1 | tee "$dir/check-tail.log"
    [ "${PIPESTATUS[0]}" = 0 ] || FAILED=1
    python3 "$CHECK21" "$dir" "$dir/mock-x11.json" "$dir/netgw.log" "$dir/tee.log" 2>&1 | tee "$dir/check-a2921.log"
    [ "${PIPESTATUS[0]}" = 0 ] || FAILED=1
    set -e
}

if [ "$CHECK_ONLY" = 1 ]; then
    say "== check-only: re-running the checks on $RUN (0 MAME boots) =="
    A2M="$OUT/tools/a2minix"
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    [ -f "$PRESTAGE" ] || { say "  FAIL no pristine copy at $PRESTAGE"; exit 1; }
    postrun
    score
    say "== MAME runs: 0 (--check-only) =="
    [ "$FAILED" = 0 ] && say "test-a2941-mame: PASS" || say "test-a2941-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-a2941-mame: --stage-only PASS"
    exit 0
fi
run
postrun
score
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-a2941-mame: PASS" || say "test-a2941-mame: FAIL"
[ "$FAILED" = 0 ]
