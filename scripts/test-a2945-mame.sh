#!/usr/bin/env bash
# test-a2945-mame.sh -- A2-945: the one-boot 4 MB (64-bank) RamWorks
# qualification of the promoted unified workstation card.
#
# The harness reads WORKSTATION_DISK out of play-maux.sh, requires its sha256
# to be ab4f1606..., copies it to a scratch disk (the promoted image must stay
# byte-identical; its sha is recorded before and after) and boots it with one
# command:
#
#   /root/a2945-ramworks.msh  uname, lsslot, free, vmstat, the bank-62 probe
#                             signature, poke/mem read-backs in pool banks
#                             48/55/62, ramtest, cbank 15, the driver line,
#                             the /bin count, df, ps, a pipeline and a file
#                             RW + rm round trip, then sync + shutdown -- all
#                             inside the script, so nothing is typed while it
#                             runs.
#
# The run sets A2_RW_BANKS=64: harness.lua masks every RamWorks $C073 write to
# 6 bits, the aliasing a card that decodes only 64 bank numbers shows -- the
# lab's documented 4 MiB (64-bank) model (scripts/test-mem-exhaust.sh's 4 MiB
# row).  MAME's rw3 device itself is a fixed 128-bank card with no size
# option, so the mask is the only 64-bank configuration MAME can express.
#
# The harness counts boot banners by their rising edge across captures and
# writes `boots=N` and `card-sha <sha>` into summary.txt; the checker requires
# N == 1 and the pinned sha.  Checks: scripts/check-a2945-captures.py, plus
# fsck.minix -f, a2minix fsck, block 0 and the container count.
#
# usage: test-a2945-mame.sh [--stage-only] [--check-only] [--out DIR]
#          [--play PATH] [--image PATH] [--pin SHA]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

PLAY="~/wozix/play-maux.sh"
IMG=""
PIN=ab4f16062f5c4a66962c0efd2ec77d54d6dc9d90d9d157b7afaadd129279d23f
OUT="$ROOT/build/a2945-mame"
STAGE=0
CHECK_ONLY=0
while [ $# -gt 0 ]; do
    case "$1" in
        --stage-only) STAGE=1; shift ;;
        --check-only) CHECK_ONLY=1; shift ;;
        --out) OUT=$2; shift 2 ;;
        --play) PLAY=$2; shift 2 ;;
        --image) IMG=$2; shift 2 ;;
        --pin) PIN=$2; shift 2 ;;
        *) echo "usage: $0 [--stage-only] [--check-only] [--out DIR] [--play PATH] [--image PATH] [--pin SHA]" >&2; exit 2 ;;
    esac
done
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a2945-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2M="$OUT/tools/a2minix"
A2SCREEN_FONT=""
PRESTAGE="$OUT/card-a2934-prestage.hdv"
CARD="$OUT/card-a2945-staged.hdv"
RUN="$OUT/run"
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

stage() {
    say "== stage: the promoted path, card pin, ROMs, tools, guest script =="
    if [ -z "$IMG" ]; then
        [ -f "$PLAY" ] || { echo "test-a2945-mame: no $PLAY" >&2; exit 1; }
        IMG=$(grep -m1 '^WORKSTATION_DISK=' "$PLAY" | cut -d'"' -f2)
        [ -n "$IMG" ] || { echo "test-a2945-mame: play-maux.sh has no WORKSTATION_DISK" >&2; exit 1; }
        say "  play-maux.sh WORKSTATION_DISK: $IMG"
    fi
    [ -f "$IMG" ] || { echo "test-a2945-mame: no card at $IMG" >&2; exit 1; }
    local sha
    sha=$(sha256sum "$IMG" | cut -d' ' -f1)
    say "  card: $(stat -c %s "$IMG") B sha256 $sha"
    if [ -n "$PIN" ]; then
        [ "$sha" = "$PIN" ] || { echo "  card pin FAIL (expected $PIN)"; exit 1; }
        say "  card pin PASS"
    fi
    printf '%s\n' "$sha" > "$OUT/promoted-sha.txt"

    local src=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { src=$c; break; }
    done
    [ -n "$src" ] || { echo "test-a2945-mame: no MAME ROMs" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools" "$ROOT/build/tmp" "$ROOT/build/gocache"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    export MAME_ROMPATH="build/a2945-mame/roms/mame;build/a2945-mame/roms/sliproms"
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    say "  roms staged at $OUT/roms; a2screen + a2minix ready"

    # the pristine copy is the pin of record; the run uses a second copy that
    # only ever differs from it by the staged /root script, so the promoted
    # image itself is never opened for writing
    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    "$A2M" put "$CARD" scripts/a2945-ramworks.msh /root/a2945-ramworks.msh --mode 0755 >/dev/null
    say "  staged /root/a2945-ramworks.msh"
    "$A2M" cat "$CARD" /root/a2945-ramworks.msh | grep -q 'A2945-DONE' || { echo "  staged script not readable"; exit 1; }
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"

    say "== stage: host self-test (0 MAME boots) =="
    python3 -I -B scripts/test_check_a2945_captures.py | tail -1
}

# A2_KEY_DELAY (4300 frames ~ 72 s) is before the `msh$' prompt, so the one
# command waits in the ring and is read the moment msh is live; sync and
# shutdown are inside the script, so nothing is typed while it runs.
build_keys() {
    local k=""
    k+=$'\r{w:300}\r{w:300}'
    k+=$'msh /root/a2945-ramworks.msh\r'
    printf '%s' "$k"
}

run() {
    local dir="$RUN" cname emu i frame=0 port
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    mkdir -p "$dir"
    # the `live' profile wires the SSC to this peer; nothing here uses the
    # serial line, the listener only has to exist (else MAME rc=4)
    port=$(python3 -c "import socket; s=socket.socket(); s.bind(('127.0.0.1',0)); print(s.getsockname()[1]); s.close()")
    python3 - "$port" >"$OUT/peer.log" 2>&1 <<'PEEREOF' &
import socket, sys
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", int(sys.argv[1]))); s.listen(1)
c, _ = s.accept()
while True:
    if not c.recv(4096):
        break
PEEREOF
    PEER_PID=$!
    sleep 0.5
    kill -0 "$PEER_PID" 2>/dev/null || { echo "test-a2945-mame: the SSC peer exited" >&2; exit 1; }

    local keys; keys=$(build_keys)
    local sha; sha=$(cat "$OUT/promoted-sha.txt")
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" -o "$dir" -p live
               -N host -P "$port" -d apple2ee -t 700 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=4300 -e A2_LIVE=1 -e A2_SSC_IRQ=on
               -e A2_RW_BANKS=64
               -e "A2_KEYS=$keys")
    say "== run: 1 boot, the 4 MB (64-bank) RamWorks qualification =="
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
        if [ $(( $(date +%s) - start )) -gt 900 ]; then why="wall cap"; break; fi
        mkdir -p "$dir/ctl" "$dir/snaps"
        touch "$dir/ctl/snap"
        i=0
        while [ ! -f "$dir/ctl/snap.done" ] && [ "$i" -lt 300 ]; do sleep 0.05; i=$((i + 1)); done
        [ -f "$dir/ctl/snap.done" ] || continue
        rm -f "$dir/ctl/snap.done"
        local png base boot_now
        for png in $(ls -t "$dir"/*.png 2>/dev/null || true); do
            frame=$((frame + 1))
            base="$dir/snaps/$(printf '%05d' "$frame")"
            mv "$png" "$base.png"
            "$A2SCREEN" -font "$A2SCREEN_FONT" "$base.png" >"$base.txt" 2>/dev/null || true
            cat "$base.txt" >>"$dir/transcript.txt"
            # a boot banner counts once: its rising edge across captures
            boot_now=0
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
    kill "$PEER_PID" 2>/dev/null || true; PEER_PID=""
    sleep 0.3
    printf 'frames=%d why=%s boots=%d card-sha %s\n' "$frame" "${why:-time budget}" "$boots" "$sha" >"$dir/summary.txt"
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
    # the promoted image itself must be byte-identical after the run
    local now
    now=$(sha256sum "$IMG" | cut -d' ' -f1)
    if [ "$now" = "$(cat "$OUT/promoted-sha.txt")" ]; then
        echo "promoted image identical" >>"$dir/postrun.txt"
    else
        echo "promoted image CHANGED $now" >>"$dir/postrun.txt"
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
    python3 "$ROOT/scripts/check-a2945-captures.py" "$dir" --expect-sha "$PIN" 2>&1 | tee "$dir/check.log"
    local rc=${PIPESTATUS[0]}
    set -e
    [ "$rc" = 0 ] || FAILED=1
    grep -q "promoted image identical" "$dir/postrun.txt" || { say "  FAIL the promoted image changed"; FAILED=1; }
}

if [ "$CHECK_ONLY" = 1 ]; then
    say "== check-only: re-running the checks on $RUN (0 MAME boots) =="
    A2M="$OUT/tools/a2minix"
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    [ -f "$PRESTAGE" ] || { say "  FAIL no pristine copy at $PRESTAGE"; exit 1; }
    [ -f "$OUT/promoted-sha.txt" ] || printf '%s\n' "$PIN" > "$OUT/promoted-sha.txt"
    [ -n "$IMG" ] || IMG=$(grep -m1 '^WORKSTATION_DISK=' "$PLAY" | cut -d'"' -f2)
    postrun
    score
    say "== MAME runs: 0 (--check-only) =="
    [ "$FAILED" = 0 ] && say "test-a2945-mame: PASS" || say "test-a2945-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-a2945-mame: --stage-only PASS"
    exit 0
fi
run
postrun
score
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-a2945-mame: PASS" || say "test-a2945-mame: FAIL"
[ "$FAILED" = 0 ]
