#!/usr/bin/env bash
# test-hardening-soak-mame.sh -- A2-925: one-boot hardening soak of the
# promoted Direct Minix workstation card (a2-906 @ 276cc414, card
# dde1aed2...).
#
# One MAME boot drives /root/soak-a2925.msh, staged on a *copy* of the card:
#
#   1. nested msh: levels 1-3 as scripts, `msh -c` exit codes 7/3/0, an
#      exported variable and PATH/HOME seen by the inner shell, and the
#      ProcBanks/ps lines back to baseline afterwards
#   2. 50x Minix churn under /tmp/soak: create 50 files, move them into a new
#      directory (rename), rename one, copy the tree with cp -r, verify all
#      50 with cksum (host oracle) and rm -rf; df blocks+inodes back to the
#      pre-churn lines
#   3. concurrent serial IRQ + disk I/O: the live profile's SSC is wired to a
#      host a2netgw (SSC Interrupts jumper ON), the guest pings 127.0.0.1 and
#      downloads a mock HTTP file twice (serial RX into disk writes) while
#      cksum/cp/cmp/lsx run, then sscstat reports the 6551 IRQ counters
#   4. the bank-59 soft stack dumped after the workload (mem -b 59) and the
#      kstat/vmstat/iostat/free telemetry, then sync + shutdown
#
# usage: test-hardening-soak-mame.sh [--stage-only] [--check-only]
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

IMG="$ROOT/build/workstation-test/ws.hdv"
PIN=dde1aed279b4c4cbe58fd0a84289bdd7a2835abda575938825a824898bcbc955
OUT="$ROOT/build/a2925-mame"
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
case "$OUT" in "$ROOT"/*) ;; *) echo "test-hardening-soak-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2SCREEN_FONT=""
A2M="$OUT/tools/a2minix"
A2GW="$OUT/tools/a2netgw"
PRESTAGE="$OUT/card-a2906-prestage.hdv"   # pristine copy of the built card
CARD="$OUT/card-a2925-staged.hdv"         # the copy the run actually uses
FAILED=0
MAME_RUNS=0
trap 'emu_container_cleanup' EXIT
say() { echo "$@"; }

# marker -> what it proves.  All of them are whole output lines, never the
# echo of a typed command.
MARK_NAMES=(boot-prompt soak-begin nest-begin nest-3-done nest-done churn-begin
            churn-created churn-done net-begin net-done stack-done telem-done
            soak-end halted)
MARK_RES=('^msh\$ ' '^SOAK-BEGIN$' '^NEST-BEGIN$' '^NEST-LEVEL-3-DONE$' '^NEST-DONE$'
          '^CHURN-BEGIN$' '^CHURN-CREATED=50$' '^CHURN-DONE$' '^NET-BEGIN$' '^NET-DONE$'
          '^STACK-DONE$' '^TELEM-DONE$' '^SOAK-END$'
          '^System halted -- it is safe to reset\.$')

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
    [ -n "$src" ] || { echo "test-hardening-soak-mame: no MAME ROMs" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    # repo-root-relative: emu-run.sh forwards -rompath into a container that
    # only mounts $ROOT at /work, so a host-absolute path is NOT FOUND
    export MAME_ROMPATH="build/a2925-mame/roms/mame;build/a2925-mame/roms/sliproms"
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    # always rebuild: a2netgw is the peer this suite qualifies, so a binary
    # left from an earlier revision must not answer for this run
    GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2GW" ./cmd/a2netgw
    say "  roms staged at $OUT/roms; a2screen + a2minix + a2netgw ready"

    # the mock HTTP port goes into the staged guest script, so it must be
    # chosen before staging and recorded for the run
    local mport gport
    # < 32768: httpget keeps its port in a 16-bit int (llvm-mos), so a
    # larger port formats negative into the URL and the gateway refuses it
    # with StInvalidDevspec (A2-926 boot 1: 35870 -> "-29666", status 165)
    mport=$((20000 + RANDOM % 11000))
    gport=$((20000 + RANDOM % 20000))
    printf '%s %s\n' "$mport" "$gport" > "$OUT/a2925.ports"
    local f
    for f in soak-a2925.msh soak-a2925-p2.msh soak-a2925-p20.msh soak-a2925-p21.msh \
             soak-a2925-p22.msh soak-a2925-p23.msh soak-a2925-p24.msh \
             soak-a2925-p3.msh soak-a2925-p4.msh; do
        sed "s/@MOCKPORT@/$mport/" "scripts/$f" > "$OUT/$f.staged"
    done
    grep -q "127.0.0.1:$mport/a2925.bin" "$OUT/soak-a2925-p3.msh.staged" || { echo "  mock port substitution failed"; exit 1; }

    # the pristine copy is the pin of record; the run uses a second copy that
    # only ever differs from it by the staged /root scripts
    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    for f in soak-a2925.msh soak-a2925-p2.msh soak-a2925-p20.msh soak-a2925-p21.msh \
             soak-a2925-p22.msh soak-a2925-p23.msh soak-a2925-p24.msh \
             soak-a2925-p3.msh soak-a2925-p4.msh \
             soak-a2925-n1.msh soak-a2925-n2.msh soak-a2925-n3.msh; do
        if [ -f "$OUT/$f.staged" ]; then
            "$A2M" put "$CARD" "$OUT/$f.staged" "/root/$f" --mode 0755 >/dev/null
        else
            "$A2M" put "$CARD" "scripts/$f" "/root/$f" --mode 0755 >/dev/null
        fi
    done
    say "  staged /root/soak-a2925{,-p2,-p20..24,-p3,-p4,-n1..3}.msh on $(basename "$CARD")"
    "$A2M" cat "$CARD" /root/soak-a2925.msh | grep -q 'SOAK-BEGIN' || { echo "  staged script not readable"; exit 1; }
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"
    say "  mock port $mport, gateway port $gport"
}

# The workload.  A2_KEY_DELAY (4000 frames ~ 66 s) covers the boot, so the
# first command is typed at an already-running `msh$'.  Each phase is its own
# console command, and the free/ps and sync/df typed between them are the
# prompt-level measurements A2-925 could not take from inside a script: by the
# time they run, msh has reaped the phase's children.  The waits only pace the
# typing; keys typed while a phase runs wait in the console buffer.
build_keys() {
    local k=""
    k+=$'\r{w:300}\r{w:300}'
    k+=$'msh /root/soak-a2925.msh\r{w:11000}'
    k+=$'free\r{w:700}'
    k+=$'ps\r{w:900}'
    k+=$'msh /root/soak-a2925-p2.msh\r{w:52000}'
    k+=$'sync\r{w:900}'
    k+=$'df /\r{w:900}'
    k+=$'msh /root/soak-a2925-p3.msh\r{w:13000}'
    k+=$'msh /root/soak-a2925-p4.msh\r{w:5000}'
    k+=$'sync\r{w:900}'
    k+=$'shutdown\r{w:2000}'
    printf '%s' "$k"
}

run() {
    local dir="$OUT/soak.run.$$" cname emu i frame=0
    local mport gport
    read -r mport gport < "$OUT/a2925.ports"
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    mkdir -p "$dir"
    # the `live' profile wires the SSC to this peer: the a2netgw speaks the
    # maux protocol for the ping/httpget phase, and its replies are the
    # serial IRQs that run while the guest writes to disk
    "$A2GW" -v -listen "127.0.0.1:$gport" -allow-ping -allow "127.0.0.1/32" \
        >"$OUT/netgw.log" 2>&1 &
    local gwpid=$!
    : > "$OUT/mock.log"
    python3 scripts/a2925-mock-http.py --port "$mport" \
        --payload-out "$OUT/a2925-payload.bin" --log "$OUT/mock.log" \
        >"$OUT/mock.out" 2>&1 &
    local mockpid=$!
    sleep 0.6
    kill -0 "$gwpid" 2>/dev/null || { echo "test-hardening-soak-mame: a2netgw exited (port $gport?)" >&2; cat "$OUT/netgw.log" >&2; exit 1; }
    kill -0 "$mockpid" 2>/dev/null || { echo "test-hardening-soak-mame: mock http exited" >&2; cat "$OUT/mock.out" >&2; exit 1; }
    local keys; keys=$(build_keys)
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" -o "$dir" -p live
               -N host -P "$gport" -d apple2ee -t 1800 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_LIVE=1 -e A2_SSC_IRQ=on
               -e "A2_KEYS=$keys")
    say "== hardening soak run: $CARD =="
    printf 'MAME_ROMPATH=%q %q' "$MAME_ROMPATH" "${cmd[0]}" >"$OUT/soak.cmd.txt"
    printf ' %q' "${cmd[@]:1}" >>"$OUT/soak.cmd.txt"; printf '\n' >>"$OUT/soak.cmd.txt"
    "${cmd[@]}" >"$OUT/soak.emu.log" 2>&1 &
    emu=$!
    MAME_RUNS=$((MAME_RUNS + 1))
    i=0
    while [ ! -d "$dir/cfg" ] && kill -0 "$emu" 2>/dev/null; do
        sleep 0.1; i=$((i + 1)); [ "$i" -gt 900 ] && break
    done
    cp "$OUT/soak.cmd.txt" "$dir/cmd.txt"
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
    kill "$gwpid" "$mockpid" 2>/dev/null || true
    wait "$gwpid" "$mockpid" 2>/dev/null || true
    # extract the untruncated guest record from the run's card, then copy the
    # host-side logs in (emu-run.sh wipes its own -o dir at start, so the
    # peers log outside it)
    if [ -f "$dir/disk.hdv" ]; then
        # guest text files carry the console's bit-7/CR encoding (A2-716):
        # strip both before anything parses them
        "$A2M" cat "$dir/disk.hdv" /root/soak-a2925.log 2>"$dir/guest.log.err" \
            | tr '\200-\377' '\000-\177' | tr '\r' '\n' >"$dir/guest.log" || true
        "$A2M" cat "$dir/disk.hdv" /root/stack59.txt 2>/dev/null \
            | tr '\200-\377' '\000-\177' | tr '\r' '\n' >"$dir/stack59.txt" || true
        # the downloads are copied with cp (raw syscalls, exact bytes)
        "$A2M" cat "$dir/disk.hdv" /root/dl1.bin >"$dir/dl1.bin" 2>/dev/null || true
        "$A2M" cat "$dir/disk.hdv" /root/dl2.bin >"$dir/dl2.bin" 2>/dev/null || true
        "$A2M" cat "$dir/disk.hdv" /bin/msh >"$dir/msh.bin" 2>/dev/null || true
        "$A2M" cat "$dir/disk.hdv" /bin/hostname >"$dir/hostname.bin" 2>/dev/null || true
    fi
    cp "$OUT/a2925-payload.bin" "$dir/" 2>/dev/null || true
    cp "$OUT/netgw.log" "$OUT/mock.log" "$dir/" 2>/dev/null || true
    printf 'frames=%d markers=%d why=%s\n' "$frame" "$next" "${why:-time budget}" >"$dir/summary.txt"
    rm -rf "$OUT/soak" 2>/dev/null || true
    mv "$dir" "$OUT/soak"
    say "  soak: $frame captures, markers $next/${#MARK_NAMES[@]}, why=${why:-time budget}"
}

checks() {
    local dir="$OUT/soak"
    say "== hardening soak checks =="
    if [ ! -f "$dir/summary.txt" ]; then
        say "  FAIL no run under $dir"; FAILED=1; return
    fi
    python3 "$ROOT/scripts/check-a2925-captures.py" "$dir" || FAILED=1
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
    say "== check-only: re-running the checks on $OUT/soak (0 MAME boots) =="
    A2M="$OUT/tools/a2minix"
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    [ -f "$PRESTAGE" ] || { say "  FAIL no pristine copy at $PRESTAGE"; exit 1; }
    checks
    say "== MAME runs: 0 (--check-only) =="
    [ "$FAILED" = 0 ] && say "test-hardening-soak-mame: PASS" || say "test-hardening-soak-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-hardening-soak-mame: --stage-only PASS"
    exit 0
fi
run
checks
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-hardening-soak-mame: PASS" || say "test-hardening-soak-mame: FAIL"
[ "$FAILED" = 0 ]
