#!/usr/bin/env bash
# test-a2939-mame.sh -- A2-939: bounded MAME qualification of the Slot 6
# Disk II / DOS 3.3 work (a2-928 + a2-932) merged into the unified card
# (a2-934 @ c0fbcc1, card build/disks/maux-direct-workstation.hdv ab4f1606...).
#
# The honest shape of this task: MAME's apple2ee Disk II NG controller needs
# two PROMs the lab does not have -- 341-0027-a.p5 (the boot PROM) and the
# d2fdc's 341-0028-a.rom (the controller's own microcode).  MAME refuses to
# run the machine without them ("Required files are missing, the machine
# cannot be run"), and the lab's profiles disable the Disk II for exactly that
# reason.  A substitute is not possible: one is boot code, the other is the
# FDC's internal microcode.  So:
#
#   * the floppy bootstrap (boot0 -> boot1 -> stage2), the a2boot chainload
#     and the menu are qualified in the CPU harness, and the stage runs those
#     suites and records their logs:
#       scripts/test-a2boot-floppy.sh   (build twice, CiderPress II nibbles,
#                                        the sim.c Disk II boot: 23 checks)
#       scripts/check-a2boot-disk2.py   (the linked chainload transfer under
#                                        a2emu65: main/ROM/text/stack/I/D)
#       scripts/test-a2boot.sh          (a2boot's menu, options, failure paths)
#       scripts/test-dos33cp.sh         (the DOS 3.3 reader on the host)
#   * the stage also captures MAME's own refusal, as the blocker of record.
#   * one MAME boot covers what MAME can: the a2boot countdown and menu (the
#     `6  Disk II slot 6` item on the glass), booting /boot/maux from the
#     menu, the DOS 3.3 reader in-guest against the host oracle (the fixture's
#     HELLO binary listed and extracted byte-exact), and sync + shutdown with
#     fsck.minix / a2minix fsck rc 0 and block 0 unchanged.
#
# usage: test-a2939-mame.sh [--stage-only] [--check-only] [--out DIR]
#          [--image PATH] [--pin SHA]
#
# --check-only re-runs the checks against the retained run and spends no
# MAME boots, so a check fix never costs one.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG="$ROOT/build/disks/maux-direct-workstation.hdv"
PIN=ab4f16062f5c4a66962c0efd2ec77d54d6dc9d90d9d157b7afaadd129279d23f
OUT="$ROOT/build/a2939-mame"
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
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a2939-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2M="$OUT/tools/a2minix"
A2SCREEN_FONT=""
PRESTAGE="$OUT/card-a2934-prestage.hdv"   # pristine copy of the built card
CARD="$OUT/card-a2939-staged.hdv"         # the copy the run actually uses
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

# marker -> what it proves.  Whole output lines, never the echo of a typed
# command (an unanchored marker once stopped a run on the echo, A2-905).
MARK_NAMES=(boot-prompt boot-ok d01 d02 d03 d04 dos-done halted)
MARK_RES=('^msh\$ ' '^A2939-BOOT-OK$' '^D01$' '^D02$' '^D03$' '^D04$'
          '^A2939-DOS-DONE$' '^System halted -- it is safe to reset\.$')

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
    say "== stage: image pin, the floppy, the fixture, host suites, the blocker =="
    [ -f "$IMG" ] || { echo "test-a2939-mame: no card at $IMG" >&2; exit 1; }
    local sha
    sha=$(sha256sum "$IMG" | cut -d' ' -f1)
    say "  image: $(stat -c %s "$IMG") B sha256 $sha"
    if [ -n "$PIN" ]; then
        [ "$sha" = "$PIN" ] || { echo "  image pin FAIL (expected $PIN)"; exit 1; }
        say "  image pin PASS"
    fi

    # the a2-932 floppy, rebuilt here (the builder assembles it twice and
    # requires the same bytes, so this is the pin of record for the run)
    scripts/build-a2boot-floppy.sh --out "$OUT/floppy.dsk" >"$OUT/floppy-build.log" 2>&1
    say "  floppy.dsk: $(stat -c %s "$OUT/floppy.dsk") B sha256 $(sha256sum "$OUT/floppy.dsk" | cut -d' ' -f1)"

    # the DOS 3.3 fixture and its host oracle (the same shape the a2-928
    # in-guest check uses: VTOC, one catalog sector, a binary HELLO)
    python3 - "$OUT/fixture.do" <<'PY'
import sys
raw = bytearray(35 * 16 * 256)
v = 17 * 16 * 256
raw[v+1:v+3] = bytes([17, 15])
raw[v+0x34:v+0x38] = bytes([35, 16, 0, 1])
c = v + 15 * 256
e = c + 11
raw[e:e+3] = bytes([18, 0, 4])
raw[e+3:e+33] = b'HELLO'.ljust(30, b' ')
raw[e+33] = 2
t = 18 * 16 * 256
raw[t+12:t+14] = bytes([18, 1])
payload = bytes(range(200))
raw[t+256:t+260] = bytes([0x00, 0x20, len(payload), 0])
raw[t+260:t+260+len(payload)] = payload
open(sys.argv[1], 'wb').write(raw)
PY
    say "  fixture.do: $(stat -c %s "$OUT/fixture.do") B (HELLO, binary, 200 B payload)"

    local src=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { src=$c; break; }
    done
    [ -n "$src" ] || { echo "test-a2939-mame: no MAME ROMs (roms/mame/apple2ee)" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    export MAME_ROMPATH="build/a2939-mame/roms/mame;build/a2939-mame/roms/sliproms"
    mkdir -p "$ROOT/build/tmp" "$ROOT/build/gocache"
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    say "  roms staged at $OUT/roms; a2screen + a2minix ready"

    # host suites (0 MAME boots): the floppy bootstrap, the chainload, the
    # menu and the DOS 3.3 reader, plus the checker's own synthetic test
    say "== stage: host suites (0 MAME boots) =="
    ./scripts/test-dos33cp.sh >"$OUT/test-dos33cp.log" 2>&1
    tail -1 "$OUT/test-dos33cp.log"
    ./scripts/test-a2boot-floppy.sh >"$OUT/test-a2boot-floppy.log" 2>&1
    tail -1 "$OUT/test-a2boot-floppy.log"
    ./scripts/test-a2boot.sh >"$OUT/test-a2boot.log" 2>&1
    tail -1 "$OUT/test-a2boot.log"
    python3 -I -B scripts/check-a2boot-disk2.py >"$OUT/check-a2boot-disk2.log" 2>&1
    tail -1 "$OUT/check-a2boot-disk2.log"
    python3 -I -B scripts/test_check_a2939_captures.py >"$OUT/test_check_a2939_captures.log" 2>&1
    tail -1 "$OUT/test_check_a2939_captures.log"
    # the host oracle for the fixture: the listing line and the extracted bytes
    build/dos33cp-test/host -l "$OUT/fixture.do" >"$OUT/host-listing.txt"
    rm -f "$OUT/host-hello.bin"        # dos33cp -x refuses an existing output
    build/dos33cp-test/host -x "$OUT/fixture.do" HELLO "$OUT/host-hello.bin"
    cmp "$OUT/host-hello.bin" <(python3 -c 'import sys; sys.stdout.buffer.write(bytes(range(200)))') ||
        { echo "  the host dos33cp oracle does not match the payload"; exit 1; }
    say "  host oracle: $(cat "$OUT/host-listing.txt") / 200 B extracted"

    # MAME's own refusal, captured: the Disk II PROMs are not in the lab's
    # ROM sets, and a substitute is impossible (boot code + FDC microcode)
    say "== stage: the MAME Disk II blocker =="
    set +e
    timeout 300 docker run --rm -v "$ROOT:/work" -w /work apple2-lab:dev sh -c \
        'mame apple2ee -rompath "build/a2939-mame/roms/mame;build/a2939-mame/roms/sliproms" -sl6 diskiing -sound none -video none -seconds_to_run 2 2>&1' \
        >"$OUT/disk2-blocker.txt" 2>&1
    set -e
    grep -q "341-0027-a.p5 NOT FOUND" "$OUT/disk2-blocker.txt" ||
        { echo "  the Disk II attempt did not fail on the missing PROM as expected"; cat "$OUT/disk2-blocker.txt"; exit 1; }
    grep -E "NOT FOUND|Fatal error" "$OUT/disk2-blocker.txt" | sed 's/^/  /'

    # the pristine copy is the pin of record; the run uses a second copy that
    # only ever differs from it by the staged fixture and script
    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    "$A2M" put "$CARD" "$OUT/fixture.do" /root/fixture.do --mode 0644 >/dev/null
    "$A2M" put "$CARD" scripts/a2939.msh /root/a2939.msh --mode 0755 >/dev/null
    say "  staged /root/fixture.do + /root/a2939.msh on $(basename "$CARD")"
    "$A2M" cat "$CARD" /root/a2939.msh | grep -q 'A2939-DOS-DONE' || { echo "  staged script not readable"; exit 1; }
    "$A2M" cat "$CARD" /root/fixture.do | cmp - "$OUT/fixture.do" || { echo "  staged fixture differs"; exit 1; }
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"
}

# The workload.  The a2boot countdown runs for 3 s somewhere around 5-15 s
# emulated and any key in it opens the menu; a spaced burst covers that
# window whatever its exact frames (the menu ignores unknown keys, so the
# tail of the burst is harmless).  Then `1` boots /boot/maux from the menu,
# the kernel loads, and the guest script runs the DOS 3.3 reader.
build_keys() {
    local k="" i
    k+=$'x'
    for i in $(seq 1 44); do k+=$'{w:20}x'; done
    k+=$'{w:20}1'                       # the menu: 1 = /boot/maux (default)
    k+=$'{w:5200}'                      # the kernel load and the Minix boot
    k+=$'msh /root/a2939.msh\r{w:3000}'
    # sync first, then halt: shutdown prints its message *before* it flushes,
    # and the harness stops the run the instant the last marker is on the
    # glass, so the VALID superblock must already be written
    k+=$'sync\r{w:1000}'
    k+=$'shutdown\r{w:2000}'
    printf '%s' "$k"
}

run() {
    local dir="$OUT/run" cname emu i frame=0 port
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    mkdir -p "$dir"

    # the `live' profile wires the SSC to this peer; nothing uses the serial
    # line in this run, the listener only has to exist (else MAME rc=4)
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
    kill -0 "$PEER_PID" 2>/dev/null || { echo "test-a2939-mame: the SSC peer exited" >&2; exit 1; }

    local keys; keys=$(build_keys)
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" -o "$dir" -p live
               -N host -P "$port" -d apple2ee -t 400 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=240 -e A2_LIVE=1 -e A2_SSC_IRQ=on
               -e "A2_KEYS=$keys")
    say "== run: one boot, a2boot menu -> Minix -> dos33cp -> shutdown =="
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
    local start pc_same=0 last_pc="" why="" seen=0 next=0 next_prev=0
    local -a mframe
    for i in "${!MARK_NAMES[@]}"; do mframe[$i]=0; done
    start=$(date +%s)
    while kill -0 "$emu" 2>/dev/null; do
        if [ $(( $(date +%s) - start )) -gt 900 ]; then why="wall cap"; break; fi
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
            if [ "$next" -lt "${#MARK_NAMES[@]}" ]; then
                local cur=0
                grep -qE "${MARK_RES[$next]}" "$base.txt" && cur=1
                if [ "$cur" = 1 ] && [ "$next_prev" = 0 ]; then
                    mframe[$next]=$frame
                    printf '%s frame=%d mame_frames=%s emu_time=%s\n' \
                        "${MARK_NAMES[$next]}" "$frame" "${mfr:-0}" "${emu_t:-0}" >>"$dir/markers.log"
                    next=$((next + 1)); next_prev=0
                    if [ "$next" -lt "${#MARK_NAMES[@]}" ] && grep -qE "${MARK_RES[$next]}" "$base.txt"; then next_prev=1; fi
                else
                    next_prev=$cur
                fi
            fi
            if [ "$next" -ge "${#MARK_NAMES[@]}" ]; then seen=1; why="all markers seen"; break; fi
            if [ -n "$pcv" ] && [ "$pcv" = "$last_pc" ]; then pc_same=$((pc_same + 1)); else pc_same=0; fi
            last_pc=$pcv
            if [ -n "$pcv" ] && [ "$pc_same" -ge 900 ]; then why="PC static at 0x$pcv"; break; fi
        done
        [ "$seen" = 1 ] && break
    done
    rm -f "$dir/ctl/snap.done"
    touch "$dir/ctl/exit" 2>/dev/null || true
    wait "$emu" 2>/dev/null || true
    kill "$PEER_PID" 2>/dev/null || true; PEER_PID=""
    sleep 0.3
    printf 'frames=%d markers=%d why=%s\n' "$frame" "$next" "${why:-time budget}" >"$dir/summary.txt"
    # the stage evidence into the run dir (the run dir was wiped by emu-run)
    for f in disk2-blocker.txt host-listing.txt fixture.do host-hello.bin \
             test-dos33cp.log test-a2boot-floppy.log test-a2boot.log \
             check-a2boot-disk2.log test_check_a2939_captures.log floppy-build.log; do
        cp "$OUT/$f" "$dir/$f" 2>/dev/null || true
    done
    if [ -f "$dir/disk.hdv" ]; then
        "$A2M" cat "$dir/disk.hdv" /root/dosfile.bin >"$dir/dosfile.bin" 2>/dev/null || true
    fi
    say "  run: $frame captures, markers $next/${#MARK_NAMES[@]}, why=${why:-time budget}"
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
    python3 "$ROOT/scripts/check-a2939-captures.py" "$dir" 2>&1 | tee "$dir/check.log"
    local rc=${PIPESTATUS[0]}
    set -e
    [ "$rc" = 0 ] || FAILED=1
}

if [ "$CHECK_ONLY" = 1 ]; then
    say "== check-only: re-running the checks on $OUT/run (0 MAME boots) =="
    A2M="$OUT/tools/a2minix"
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    [ -f "$PRESTAGE" ] || { say "  FAIL no pristine copy at $PRESTAGE"; exit 1; }
    postrun
    score
    say "== MAME runs: 0 (--check-only) =="
    [ "$FAILED" = 0 ] && say "test-a2939-mame: PASS" || say "test-a2939-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-a2939-mame: --stage-only PASS"
    exit 0
fi
run
postrun
score
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-a2939-mame: PASS" || say "test-a2939-mame: FAIL"
[ "$FAILED" = 0 ]
