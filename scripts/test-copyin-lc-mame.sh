#!/usr/bin/env bash
# test-copyin-lc-mame.sh -- A2-920: one-boot MAME qualification of the A2-909
# COPYIN_ENTRY in the Language Card ($E000, four bytes a round).
#
# The card is a2-909 @ 68ea340: COPYIN_ENTRY (aux -> Main, every file read and
# every syscall buffer) now runs at $E000 when the card reads RAM -- the page-1
# entry (kernel patch 0010) jumps to COPYIN_LC, 172 bytes __init copies into
# the card's common half from direct.init's text buffer.  Under 32 bytes it is
# the old 2x loop; from 32 it patches four lda/sta abs,y pairs and copies four
# bytes a round (12.46 cycles a byte against 15.47 on 128-255 byte calls).
#
# One MAME boot drives /root/a2920.msh on a *copy* of the card, and the guest's
# own cksum output is judged against the host's cksum over the same bytes, so a
# single wrong byte anywhere in the path fails:
#
#   1. inventory: id, uname -a, lsslot, lsblk, free, df /
#   2. `ls /bin | wc -l` and `ls -l /bin | wc -l` -> 182 (a long pipe)
#   3. cksum of /bin/msh (46,425 B) and /boot/maux (87,040 B): ~170 and ~340
#      chained COPYIN calls
#   4. the /root/sNN length sweep staged by this harness: 16, 17, 31 (short
#      loop), 32 (first long call), 33/34/35 (the 1/2/3 tail bytes), 255, 256,
#      257, 300, 1024, 4096 -- `wc -c` and `cksum` of all thirteen
#   5. a /tmp write + cat read-back + unlink round trip
#   6. credtest and resvtest (the M9 surface), then `sync` and `shutdown`
#
# Every step prints its own marker line (`echo ..`), so a marker can never
# match the typed command text.
#
# usage: test-copyin-lc-mame.sh [--stage-only] [--check-only] [--out DIR]
#          [--image PATH] [--pin SHA]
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
PIN=f0213dd68d520db440619fb5866d4c1a87dbfd9b6a1ac574edc18d1098461561
OUT="$ROOT/build/a2920-mame"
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
case "$OUT" in "$ROOT"/*) ;; *) echo "test-copyin-lc-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2SCREEN_FONT=""
A2M="$OUT/tools/a2minix"
PRESTAGE="$OUT/card-a2909-prestage.hdv"   # pristine copy of the built card
CARD="$OUT/card-a2920-staged.hdv"         # the copy the run actually uses
SWEEP="$OUT/sweep"                        # the length sweep, deterministic bytes
EXPECTED="$OUT/host-expected.txt"         # what the host says the answers are
FAILED=0
MAME_RUNS=0
trap 'emu_container_cleanup' EXIT
say() { echo "$@"; }

# marker -> what it proves.  All of them are whole output lines, never the
# echo of a typed command; the leading blanks are allowed because lab-format
# output (LF-only) can leave the console in a staircase.
MARK_NAMES=(boot-prompt start id uname lsslot lsblk free df bin binl ls wc
            ckmsh ckmx true sweepw sweepc tmp cred resv done halted)
MARK_RES=('^msh\$ '
          '^[[:space:]]*A2920-START[[:space:]]*$'
          '^[[:space:]]*A2920-ID[[:space:]]*$'
          '^[[:space:]]*A2920-UNAME[[:space:]]*$'
          '^[[:space:]]*A2920-LSSLOT[[:space:]]*$'
          '^[[:space:]]*A2920-LSBLK[[:space:]]*$'
          '^[[:space:]]*A2920-FREE[[:space:]]*$'
          '^[[:space:]]*A2920-DF[[:space:]]*$'
          '^[[:space:]]*A2920-BIN[[:space:]]*$'
          '^[[:space:]]*A2920-BINL[[:space:]]*$'
          '^[[:space:]]*A2920-LS[[:space:]]*$'
          '^[[:space:]]*A2920-WC[[:space:]]*$'
          '^[[:space:]]*A2920-CKMSH[[:space:]]*$'
          '^[[:space:]]*A2920-CKMX[[:space:]]*$'
          '^[[:space:]]*A2920-TRUE[[:space:]]*$'
          '^[[:space:]]*A2920-SWEEPW[[:space:]]*$'
          '^[[:space:]]*A2920-SWEEPC[[:space:]]*$'
          '^[[:space:]]*A2920-TMP[[:space:]]*$'
          '^[[:space:]]*A2920-CRED[[:space:]]*$'
          '^[[:space:]]*A2920-RESV[[:space:]]*$'
          '^[[:space:]]*A2920-DONE[[:space:]]*$'
          '^[[:space:]]*System halted -- it is safe to reset\.[[:space:]]*$')

SWEEP_LENS=(16 17 31 32 33 34 35 255 256 257 300 1024 4096)

make_sweep() {
    # deterministic bytes: (i*7+3) & 0xFF, so the host can recompute every
    # cksum without the card
    python3 - "$SWEEP" "${SWEEP_LENS[@]}" <<'PY'
import os, sys
d, lens = sys.argv[1], [int(x) for x in sys.argv[2:]]
os.makedirs(d, exist_ok=True)
for n in lens:
    open(os.path.join(d, "s%d" % n), "wb").write(bytes((i * 7 + 3) & 0xFF for i in range(n)))
PY
}

expected() {
    # the host's own answers, recomputed from the pristine card: the two big
    # cksums and the sweep's cksums and sizes.  /usr/bin/cksum is the host's
    # POSIX cksum, the same algorithm cksum.s documents (its five vectors match
    # this host's cksum and a from-scratch Python model of it).
    make_sweep
    [ -f "$SWEEP/bin-msh.bin" ] || "$A2M" cat "$PRESTAGE" /bin/msh > "$SWEEP/bin-msh.bin"
    [ -f "$SWEEP/boot-maux.bin" ] || "$A2M" cat "$PRESTAGE" /boot/maux > "$SWEEP/boot-maux.bin"
    {
        printf 'SIZE bin/msh %s\n' "$(stat -c %s "$SWEEP/bin-msh.bin")"
        printf 'SIZE boot/maux %s\n' "$(stat -c %s "$SWEEP/boot-maux.bin")"
        printf 'CK bin/msh %s %s\n' "$(/usr/bin/cksum < "$SWEEP/bin-msh.bin" | cut -d' ' -f1)" "$(stat -c %s "$SWEEP/bin-msh.bin")"
        printf 'CK boot/maux %s %s\n' "$(/usr/bin/cksum < "$SWEEP/boot-maux.bin" | cut -d' ' -f1)" "$(stat -c %s "$SWEEP/boot-maux.bin")"
        for n in "${SWEEP_LENS[@]}"; do
            printf 'SWEEP s%d %s %s\n' "$n" "$(stat -c %s "$SWEEP/s$n")" \
                "$(/usr/bin/cksum < "$SWEEP/s$n" | cut -d' ' -f1)"
        done
    } >"$EXPECTED"
    say "  host expected values -> $(basename "$EXPECTED")"
    sed 's/^/    /' "$EXPECTED"
}

stage() {
    say "== stage: image pin, ROMs, tools, guest script =="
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
    [ -n "$src" ] || { echo "test-copyin-lc-mame: no MAME ROMs" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    # repo-root-relative: emu-run.sh forwards -rompath into a container that
    # only mounts $ROOT at /work, so a host-absolute path is NOT FOUND
    export MAME_ROMPATH="build/a2920-mame/roms/mame;build/a2920-mame/roms/sliproms"
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    say "  roms staged at $OUT/roms; a2screen + a2minix ready"

    # the pristine copy is the pin of record; the run uses a second copy that
    # only ever differs from it by the staged /root files
    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    # the host's expected answers come from the pristine card
    say "== host expected values =="
    mkdir -p "$SWEEP"
    "$A2M" cat "$PRESTAGE" /bin/msh > "$SWEEP/bin-msh.bin"
    "$A2M" cat "$PRESTAGE" /boot/maux > "$SWEEP/boot-maux.bin"
    expected
    # stage under the exact names the key schedule and the guest script type
    "$A2M" put "$CARD" scripts/copyin-a2920.msh /root/a2920.msh --mode 0755 >/dev/null
    local n
    for n in "${SWEEP_LENS[@]}"; do
        "$A2M" put "$CARD" "$SWEEP/s$n" "/root/s$n" --mode 0644 >/dev/null
    done
    say "  staged /root/a2920.msh + ${#SWEEP_LENS[@]} sweep files on $(basename "$CARD")"
    # verify the staged copy before spending a boot: the path a2minix put
    # writes to is the TARGET path, not the source basename
    "$A2M" cat "$CARD" /root/a2920.msh > "$OUT/staged-check.msh" || { echo "  staged script not readable"; exit 1; }
    if cmp -s "$OUT/staged-check.msh" scripts/copyin-a2920.msh; then
        say "  staged /root/a2920.msh is byte-identical to scripts/copyin-a2920.msh"
    else
        echo "  staged script differs from the source"; exit 1
    fi
    for n in 4096 16; do
        "$A2M" cat "$CARD" "/root/s$n" > "$OUT/staged-check-s$n"
        if cmp -s "$OUT/staged-check-s$n" "$SWEEP/s$n"; then
            say "  staged /root/s$n is byte-identical ($(stat -c %s "$SWEEP/s$n") B)"
        else
            echo "  staged /root/s$n differs"; exit 1
        fi
    done
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"
    "$A2M" ls "$CARD" /root | tr ' ' '\n' | grep -c 'a2920\|^s[0-9]' | sed 's/^/  \/root a2920+s entries: /' || true
}

# The workload.  A2_KEY_DELAY (4700 frames ~ 78 s) covers the boot, so the
# first command is typed at an already-running `msh$'.  The sync/shutdown keys
# typed while the script runs stay in the console buffer and are read when the
# script returns, so the wait below only has to be long enough to be typical,
# not exact.
build_keys() {
    local k=""
    k+=$'\r{w:300}\r{w:300}'
    k+=$'msh /root/a2920.msh\r{w:20000}'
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
    say "== run: $CARD =="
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
    say "  run: $frame captures, markers $next/${#MARK_NAMES[@]}, why=${why:-time budget}"
}

checks() {
    local dir="$OUT/unified"
    say "== checks =="
    if [ ! -f "$dir/summary.txt" ]; then
        say "  FAIL no run under $dir"; FAILED=1; return
    fi
    # always regenerate: the expected values are deterministic, and a stale
    # file from an earlier format must not be able to answer for this run
    say "== host expected values =="
    expected
    python3 "$ROOT/scripts/check-a2920-captures.py" "$dir" "$EXPECTED" || FAILED=1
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
    [ "$FAILED" = 0 ] && say "test-copyin-lc-mame: PASS" || say "test-copyin-lc-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-copyin-lc-mame: --stage-only PASS"
    exit 0
fi
run
checks
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-copyin-lc-mame: PASS" || say "test-copyin-lc-mame: FAIL"
[ "$FAILED" = 0 ]
