#!/usr/bin/env bash
# test-workstation-unified-mame.sh -- A2-913: one-boot qualification of the
# unified Direct Minix workstation card.
#
# The card is a2-906 @ ff2b36f: a2-900 @ 11f052b (lsslot ROM-safe read,
# /dev/s7dM lsblk, lsx 256+, xsysmon batching, halt/reboot, A2-899 VFS safety)
# merged with a2-902 @ fd629de (M9 phase 1-3: sessions and su/setuid,
# write/wall/mesg, root's bank+OFT reserve, the console wake, a volume that
# stays dirty, a clock) plus the Bank-59 soft-stack gates.
#
# One MAME boot drives /root/a2913-1.msh, staged on a *copy* of the card:
#
#   1. inventory and the a2-900 tools: lsslot, lsblk (/dev/s7d1 + /dev/s7d2),
#      free (ProcBanks + OFT), df /
#   2. `lsx -l /bin | wc -l` -> BIN=182
#   3. the M9 surface: id (root), the no-clock refusal then settime + date,
#      `ls -l` stamping a new file, credtest (four uids, file modes),
#      resvtest (root's bank and OFT reserve)
#   4. a Minix write + read-verify + unlink under /tmp
#   5. `su apple` with a wrong password at the parent shell: the set-user-ID
#      prompt, refused, back to the same shell
#   6. `sync`, then `bye` -> a2boot -> second `msh$` prompt ->
#      /root/a2913-2.msh -> UNIFIED-AFTER-OK
#
# Every step prints its own marker line (`echo U..`), so a marker can never
# match the typed command text -- an unanchored marker once stopped A2-905 on
# the echo of the command instead of its output.
#
# usage: test-workstation-unified-mame.sh [--stage-only] [--check-only]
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
PIN=dde1aed279b4c4cbe58fd0a84289bdd7a2835abda575938825a824898bcbc955
OUT="$ROOT/build/a2913-mame"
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
case "$OUT" in "$ROOT"/*) ;; *) echo "test-workstation-unified-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2SCREEN_FONT=""
A2M="$OUT/tools/a2minix"
PRESTAGE="$OUT/card-a2906-prestage.hdv"   # pristine copy of the built card
CARD="$OUT/card-a2913-staged.hdv"         # the copy the run actually uses
FAILED=0
MAME_RUNS=0
trap 'emu_container_cleanup' EXIT
say() { echo "$@"; }

# marker -> what it proves.  All of them are whole output lines, never the
# echo of a typed command.
MARK_NAMES=(boot-prompt boot-ok u01 u02 u03 u04 u05 u06 u07 u08 u09 u10 u11 u12 u13 u14
            part1 su-refused after-reboot u21 u22 u23 u24 u25 part2 halted)
MARK_RES=('^msh\$ ' '^UNIFIED-BOOT-OK$' '^U01$' '^U02$' '^U03$' '^U04$' '^U05$'
          '^U06$' '^U07$' '^U08$' '^U09$' '^U10$' '^U11$' '^U12$' '^U13$' '^U14$'
          '^UNIFIED-PART1-DONE$' '^su: Authentication failure$'
          '^UNIFIED-AFTER-OK$' '^U21$' '^U22$' '^U23$' '^U24$' '^U25$'
          '^UNIFIED-PART2-DONE$' '^System halted -- it is safe to reset\.$')

stage() {
    say "== stage: image pin, ROMs, tools, guest scripts =="
    local sha; sha=$(sha256sum "$IMG" | cut -d' ' -f1)
    say "  image: $(stat -c %s "$IMG") B sha256 $sha"
    if [ -n "$PIN" ]; then
        [ "$sha" = "$PIN" ] || { echo "  image pin FAIL (expected $PIN)"; exit 1; }
        say "  image pin PASS"
    fi
    local src=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { src=$c; break; }
    done
    [ -n "$src" ] || { echo "test-workstation-unified-mame: no MAME ROMs" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    # repo-root-relative: emu-run.sh forwards -rompath into a container that
    # only mounts $ROOT at /work, so a host-absolute path is NOT FOUND
    export MAME_ROMPATH="build/a2913-mame/roms/mame;build/a2913-mame/roms/sliproms"
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    say "  roms staged at $OUT/roms; a2screen + a2minix ready"

    # the pristine copy is the pin of record; the run uses a second copy that
    # only ever differs from it by the staged /root scripts
    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    # stage under the short names the key schedule types: msh cannot open a
    # path that is not there, and `msh /root/unified-a2913-1.msh` was one boot
    # spent learning that the basename of the source file is not the name on
    # the card
    "$A2M" put "$CARD" scripts/unified-a2913-1.msh /root/a2913-1.msh --mode 0755 >/dev/null
    "$A2M" put "$CARD" scripts/unified-a2913-2.msh /root/a2913-2.msh --mode 0755 >/dev/null
    say "  staged /root/a2913-1.msh + /root/a2913-2.msh on $(basename "$CARD")"
    "$A2M" cat "$CARD" /root/a2913-1.msh >/dev/null || { echo "  staged script not readable"; exit 1; }
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"
    "$A2M" ls "$CARD" /root | tr ' ' '\n' | grep -c 'a2913' | sed 's/^/  \/root a2913 entries: /'
}

# The workload.  A2_KEY_DELAY (4700 frames ~ 78 s) covers the boot, so the
# first command is typed at an already-running `msh$'.  Part 1 is one script
# invocation; the keys typed while it runs stay in the console buffer and are
# read when the script returns.
build_keys() {
    local k=""
    k+=$'\r{w:300}\r{w:300}'
    k+=$'msh /root/a2913-1.msh\r{w:42000}'
    k+=$'su apple\r{w:2500}wrongpw\r{w:3000}'
    k+=$'sync\r{w:1200}'
    k+=$'bye\r{w:8000}'
    k+=$'msh /root/a2913-2.msh\r{w:6000}'
    # sync first, then halt: shutdown prints its message *before* it flushes,
    # and the harness stops the run the instant the last marker is on the
    # glass, so the VALID superblock must already be written
    k+=$'sync\r{w:1500}'
    k+=$'shutdown\r{w:1500}'
    printf '%s' "$k"
}

run() {
    local dir="$OUT/unified.run.$$" cname port peer emu i frame=0
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    port=$((20000 + RANDOM % 20000))
    mkdir -p "$dir"
    # the `live' profile wires the SSC to this peer; it also keeps the A2-892
    # SSC-RX stress running while the commands are typed
    python3 - "$port" "$dir/serial.log" "$dir/serial.tx" >"$OUT/unified.peer.log" 2>&1 <<'PY' &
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
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" -o "$dir" -p live
               -N host -P "$port" -d apple2ee -t 1400 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=4700 -e A2_LIVE=1 -e "A2_KEYS=$keys")
    say "== unified run: $CARD =="
    printf 'MAME_ROMPATH=%q %q' "$MAME_ROMPATH" "${cmd[0]}" >"$OUT/unified.cmd.txt"
    printf ' %q' "${cmd[@]:1}" >>"$OUT/unified.cmd.txt"; printf '\n' >>"$OUT/unified.cmd.txt"
    "${cmd[@]}" >"$OUT/unified.emu.log" 2>&1 &
    emu=$!
    MAME_RUNS=$((MAME_RUNS + 1))
    i=0
    while [ ! -d "$dir/cfg" ] && kill -0 "$emu" 2>/dev/null; do
        sleep 0.1; i=$((i + 1)); [ "$i" -gt 900 ] && break
    done
    cp "$OUT/unified.cmd.txt" "$dir/cmd.txt"
    mkdir -p "$dir/ctl" "$dir/snaps"
    : >"$dir/transcript.txt"; : >"$dir/timing.log"; : >"$dir/markers.log"
    local start pc_same=0 last_pc="" why="" seen=0 next=0 next_prev=0
    local -a mframe
    for i in "${!MARK_NAMES[@]}"; do mframe[$i]=0; done
    start=$(date +%s)
    while kill -0 "$emu" 2>/dev/null; do
        if [ $(( $(date +%s) - start )) -gt 2100 ]; then why="wall cap"; break; fi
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
    rm -rf "$OUT/unified" 2>/dev/null || true
    mv "$dir" "$OUT/unified"
    say "  unified: $frame captures, markers $next/${#MARK_NAMES[@]}, why=${why:-time budget}"
}

checks() {
    local dir="$OUT/unified"
    say "== unified checks =="
    if [ ! -f "$dir/summary.txt" ]; then
        say "  FAIL no run under $dir"; FAILED=1; return
    fi
    python3 "$ROOT/scripts/check-a2913-captures.py" "$dir" || FAILED=1
    # host: the card is clean, block 0 intact, no container left behind
    local img="$dir/disk.hdv"
    if [ -f "$img" ]; then
        if fsck.minix -f "$img" >"$dir/fsck.minix.log" 2>&1; then say "  ok   fsck.minix -f after the run"; else say "  FAIL fsck.minix: $(tail -1 "$dir/fsck.minix.log")"; FAILED=1; fi
        if "$A2M" fsck "$img" >"$dir/a2minix-fsck.log" 2>&1; then say "  ok   a2minix fsck (s_state clean)"; else say "  FAIL a2minix fsck: $(tail -1 "$dir/a2minix-fsck.log")"; FAILED=1; fi
        if cmp -n 1024 "$PRESTAGE" "$img" >"$dir/block0.cmp" 2>&1; then say "  ok   block 0 unchanged"; else say "  FAIL block 0 changed"; FAILED=1; fi
        say "  postrun   $(sha256sum "$img" | cut -d' ' -f1)"
    else
        say "  FAIL no post-run image"; FAILED=1
    fi
    say "== containers left: $(emu_container_left) =="
}

if [ "$CHECK_ONLY" = 1 ]; then
    say "== check-only: re-running the checks on $OUT/unified (0 MAME boots) =="
    A2M="$OUT/tools/a2minix"
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    [ -f "$PRESTAGE" ] || { say "  FAIL no pristine copy at $PRESTAGE"; exit 1; }
    checks
    say "== MAME runs: 0 (--check-only) =="
    [ "$FAILED" = 0 ] && say "test-workstation-unified-mame: PASS" || say "test-workstation-unified-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-workstation-unified-mame: --stage-only PASS"
    exit 0
fi
run
checks
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-workstation-unified-mame: PASS" || say "test-workstation-unified-mame: FAIL"
[ "$FAILED" = 0 ]
