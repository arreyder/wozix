#!/usr/bin/env bash
# test-workstation-userland-mame.sh -- A2-894: the userland polish pack on a
# Direct Minix workstation card, in real headless MAME.
#
#   lsx /bin | wc -l        -> L1=170  (168+ programs, no truncation at 128)
#   lsx -l /bin | wc -l     -> L2=170  (the long format completes for all)
#   lsslot                  -> unchanged default output
#   lsslot -v               -> ROM CRC, slot ROM CRCs, softswitch page
#   reboot                  -> hard link to bye; second prompt through a2boot
#
# Every step ends with a unique `echo M...` marker, so a command that hung or
# failed never reaches the next one.
#
# usage: test-workstation-userland-mame.sh [--stage-only] [--check-only]
#          [--out DIR] [--image PATH] [--pin SHA]
#
# --check-only re-runs the checks against the retained run under --out and
# spends no MAME boots, so a check fix never costs one.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG="$ROOT/build/disks/maux-direct-workstation.hdv"
PIN=5b4e2f40a4099d0af9fd756a13ac658284098a663a43d43d666f7cfa185cac9e
OUT="$ROOT/build/a2894-mame"
STAGE=0
CHECK_ONLY=0
while [ $# -gt 0 ]; do
    case "$1" in
        --stage-only) STAGE=1; shift ;;
        --check-only) CHECK_ONLY=1; shift ;;
        --out) OUT=$2; shift 2 ;;
        --image) IMG=$2; shift 2 ;;
        --pin) PIN=$2; shift 2 ;;
        *) echo "usage: $0 [--stage-only] [--out DIR] [--image PATH] [--pin SHA]" >&2; exit 2 ;;
    esac
done
case "$OUT" in "$ROOT"/*) ;; *) echo "test-workstation-userland-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$ROOT/build/tools/a2screen"
A2SCREEN_FONT="$ROOT/build/roms/mame/apple2ee/342-0265-a.chr"
A2M="$ROOT/build/tools/a2minix"
FAILED=0
MAME_RUNS=0
trap 'emu_container_cleanup' EXIT
say() { echo "$@"; }

# marker -> what it proves
MARK_NAMES=(boot-prompt lsx-count lsx-long lsslot lsslot-v sw rebooted)
MARK_RES=('msh\$' 'L1=170' 'L2=170' 'Super Serial Card' 'rom crc  D000-FFFF' 'LCBANK2=' 'MREBOOT')
LAST_MARK=$(( ${#MARK_NAMES[@]} - 1 ))

stage() {
    say "== stage: image pin, ROMs, a2screen =="
    local sha; sha=$(sha256sum "$IMG" | cut -d' ' -f1)
    say "  image: $(stat -c %s "$IMG") B sha256 $sha"
    [ "$sha" = "$PIN" ] || { echo "  image pin FAIL (expected $PIN)"; exit 1; }
    say "  image pin PASS"
    local src=""
    for c in "$ROOT/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { src=$c; break; }
    done
    [ -n "$src" ] || { echo "test-workstation-userland-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf build/roms build/sliproms
    mkdir -p build/roms build/sliproms/a2ssc
    cp -a "$src" build/roms/mame
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$ROOT"'/build/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    export MAME_ROMPATH="build/roms/mame;build/sliproms"
    [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM" >&2; exit 1; }
    go build -o "$A2SCREEN" ./cmd/a2screen
    say "  roms staged; a2screen built"
}

# The workload.  ESC (0x1b) and ^C (0x03) are literal control bytes; the
# console takes ESC plus the next key for a Meta pair, so a lead of two spaces
# follows an Esc.  Each step ends with a unique echo marker.
build_keys() {
    local k=""
    k+=$'\r{w:200}\r{w:200}\r{w:200}'
    # lsx: the A2-704 cap truncated /bin at 128; /bin now has 170 entries
    k+=$'echo L1=$(lsx /bin | wc -l)\r{w:1500}echo ML1\r{w:400}'
    k+=$'echo L2=$(lsx -l /bin | wc -l)\r{w:2500}echo ML2\r{w:400}'
    k+=$'lsslot\r{w:900}echo ML3\r{w:400}'
    k+=$'lsslot -v\r{w:4000}echo ML4\r{w:400}'
    # reboot is a hard link to bye (one inode, two names)
    k+=$'reboot\r{w:3600}echo MREBOOT\r'
    printf '%s' "$k"
}

run() {
    local dir="$OUT/interactive.$$" cname port peer emu i frame=0
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    port=$((20000 + RANDOM % 20000))
    mkdir -p "$dir"
    # A2-892: keep the SSC RX active while the commands run (the COPYOUT_ENTRY
    # / bank-copy stress): send one byte every 0.2 s and log what came back.
    python3 - "$port" "$dir/serial.log" "$dir/serial.tx" >"$OUT/interactive.peer.log" 2>&1 <<'PY' &
import socket, sys, time, threading
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", int(sys.argv[1]))); s.listen(1)
c, _ = s.accept(); f = open(sys.argv[2], "wb"); tx = open(sys.argv[3], "wb")
def sender():
    n = 0
    while True:
        try:
            c.sendall(bytes([0x41 + (n % 26)]))
            tx.write(b"A"); tx.flush(); n += 1
        except Exception:
            return
        time.sleep(0.2)
threading.Thread(target=sender, daemon=True).start()
while True:
    d = c.recv(4096)
    if not d: break
    f.write(d); f.flush()
PY
    peer=$!
    local keys; keys=$(build_keys)
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$IMG" -o "$dir" -p live
               -N host -P "$port" -d apple2ee -t 750 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=4700 -e A2_LIVE=1 -e "A2_KEYS=$keys")
    say "== userland run: $IMG =="
    printf 'MAME_ROMPATH=%q %q' "$MAME_ROMPATH" "${cmd[0]}" >"$OUT/interactive.cmd.txt"
    printf ' %q' "${cmd[@]:1}" >>"$OUT/interactive.cmd.txt"; printf '\n' >>"$OUT/interactive.cmd.txt"
    "${cmd[@]}" >"$OUT/interactive.emu.log" 2>&1 &
    emu=$!
    MAME_RUNS=$((MAME_RUNS + 1))
    i=0
    while [ ! -d "$dir/cfg" ] && kill -0 "$emu" 2>/dev/null; do
        sleep 0.1; i=$((i + 1)); [ "$i" -gt 600 ] && break
    done
    cp "$OUT/interactive.cmd.txt" "$dir/cmd.txt"
    mkdir -p "$dir/ctl" "$dir/snaps"
    : >"$dir/transcript.txt"; : >"$dir/timing.log"; : >"$dir/markers.log"
    local start pc_same=0 last_pc="" why="" seen=0 next=0 next_prev=0
    local -a mframe
    for i in "${!MARK_NAMES[@]}"; do mframe[$i]=0; done
    start=$(date +%s)
    while kill -0 "$emu" 2>/dev/null; do
        if [ $(( $(date +%s) - start )) -gt 1800 ]; then break; fi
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
    kill "$peer" 2>/dev/null || true
    wait "$peer" 2>/dev/null || true
    printf 'frames=%d markers=%d why=%s\n' "$frame" "$next" "${why:-time budget}" >"$dir/summary.txt"
    rm -rf "$OUT/interactive" 2>/dev/null || true
    mv "$dir" "$OUT/interactive"
    say "  interactive: $frame captures, markers $next/${#MARK_NAMES[@]}, why=${why:-time budget}"
}

checks() {
    local dir="$OUT/interactive"
    local tr="$dir/transcript.txt"
    say "== userland checks =="
    local i name
    for i in "${!MARK_NAMES[@]}"; do
        name=${MARK_NAMES[$i]}
        if grep -qE "${MARK_RES[$i]}" "$tr"; then say "  ok   $name"; else say "  FAIL $name (marker ${MARK_RES[$i]} not seen)"; FAILED=1; fi
    done
    # no listing may have truncated: 170 > the old 128 cap
    if grep -q 'truncated' "$tr"; then say "  FAIL a listing truncated"; FAILED=1; else say "  ok   no truncation notice"; fi
    # the default lsslot output must not carry any -v line: find the capture
    # where plain `lsslot` was typed and check it before -v ever ran
    local plain=""
    for f in "$dir"/snaps/*.txt; do
        # the capture must already show the output, not just the typed command
        if grep -q 'msh\$ lsslot' "$f" && grep -q 'slot 2   Super Serial Card' "$f" && ! grep -q 'lsslot -v' "$f"; then plain="$f"; break; fi
    done
    if [ -n "$plain" ]; then
        if grep -q 'rom crc\|LCBANK2=' "$plain"; then say "  FAIL default lsslot printed -v lines"; FAILED=1; else say "  ok   default lsslot has no -v lines"; fi
        if grep -q 'CPU      65C02' "$plain" && grep -q 'ROM      ' "$plain" && \
           grep -q 'banks    ' "$plain" && grep -q 'slot 2   Super Serial Card' "$plain" && \
           grep -q 'slot 7   SmartPort' "$plain"; then say "  ok   default lsslot keeps its base lines"; else say "  FAIL default lsslot base lines"; FAILED=1; fi
    else
        say "  FAIL no capture of the plain lsslot run"; FAILED=1
    fi
    # the -v run must show the ROM CRC, a slot CRC and the switch page
    if grep -q 'rom crc  D000-FFFF' "$tr"; then say "  ok   lsslot -v prints the motherboard ROM CRC"; else say "  FAIL no ROM CRC"; FAILED=1; fi
    # A2-1254: C500-C5FF (one slot digit), not the old C0500-C05FF seen on
    # real silicon. Slots are 1..7; a two-digit hex slot here is the typo.
    if grep -q 'rom      C[1-7]00-C[1-7]FF crc' "$tr"; then say "  ok   lsslot -v prints per-slot ROM CRCs"; else say "  FAIL no slot ROM CRC"; FAILED=1; fi
    if grep -q 'FBBF=' "$tr"; then say "  ok   lsslot -v prints \$FBBF"; else say "  FAIL no FBBF"; FAILED=1; fi
    if grep -q 'sw raw   C011-1F' "$tr" && grep -q 'switches ' "$tr"; then say "  ok   lsslot -v prints the softswitch page"; else say "  FAIL no softswitch page"; FAILED=1; fi
    # host: the card is clean and block 0 intact
    local img="$dir/disk.hdv"
    if [ -f "$img" ]; then
        if fsck.minix -f "$img" >"$dir/fsck.minix.log" 2>&1; then say "  ok   fsck.minix -f after reboot"; else say "  FAIL fsck.minix"; FAILED=1; fi
        if "$A2M" fsck "$img" >"$dir/a2minix-fsck.log" 2>&1; then say "  ok   a2minix fsck"; else say "  FAIL a2minix fsck"; FAILED=1; fi
        if cmp -n 1024 "$IMG" "$img" >"$dir/block0.cmp" 2>&1; then say "  ok   block 0 unchanged"; else say "  FAIL block 0 changed"; FAILED=1; fi
    else
        say "  FAIL no post-run image"; FAILED=1
    fi
}

if [ "$CHECK_ONLY" = 1 ]; then
    A2M="$ROOT/build/tools/a2minix"
    say "== check-only: re-running the checks on $OUT/interactive (0 MAME boots) =="
    checks
    say "== containers left: $(emu_container_left) =="
    say "== MAME runs: 0 (--check-only) =="
    [ "$FAILED" = 0 ] && say "test-workstation-userland-mame: PASS" || say "test-workstation-userland-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-workstation-userland-mame: --stage-only PASS"
    exit 0
fi
run
checks
say "== containers left: $(emu_container_left) =="
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-workstation-userland-mame: PASS" || say "test-workstation-userland-mame: FAIL"
[ "$FAILED" = 0 ]
