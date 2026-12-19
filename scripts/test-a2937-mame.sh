#!/usr/bin/env bash
# test-a2937-mame.sh -- A2-937: bounded MAME qualification of the unified
# next-gen Direct Minix workstation card (a2-934 @ 7c0e1b23).
#
# The card is a2-933's merge of all eight tracks (COPYIN_LC $E000-$E0BF, msh
# line edit, a2xterm, Direct Minix networking, Disk II/DOS 3.3, /lib/drv at
# $E100-$FEFF + nsc.drv, the floppy bootstrap) plus a2-934's slot-5 softSP
# and Uthernet II probe in lsslot.
#
# One MAME boot drives /root/a2937-{1,2,3}.msh, staged on a *copy* of the card:
#
#   1. core smoke: uname -a, lsslot (motherboard, SmartPort, the W5100 probe),
#      lsblk, free, df /, vmstat, iostat, uptime, `lsx -l /bin | wc -l`,
#      `dmesg | grep Driver` (nsc.drv loaded by __init), a pipeline and
#      arithmetic, the clockless `date`, `settime` + `date`, ls -l stamping,
#      and a /tmp write/read/remove
#   2. networking at NET_REPLY_WINDOW=1 (A2-927: windows >1 overrun the 6551):
#      sscstat before, ping 127.0.0.1, two httpget downloads of the mock's
#      960-byte payload through the host a2netgw, cksum each, sscstat after
#   3. xsysmon -n 2 against the playground X11 mock, over the same gateway
#
# The run ends with sync + shutdown.  Host-side afterwards: fsck.minix -f,
# a2minix fsck, block 0 against the pristine pin, and the container count.
# A passive relay between MAME and the gateway logs every recv() event, so
# the reply bytes on the wire are an independent witness.
#
# usage: test-a2937-mame.sh [--stage-only] [--check-only] [--out DIR]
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
OUT="$ROOT/build/a2937-mame"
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
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a2937-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2M="$OUT/tools/a2minix"
A2GW="$OUT/tools/a2netgw"
A2SCREEN_FONT=""
PRESTAGE="$OUT/card-a2934-prestage.hdv"   # pristine copy of the built card
CARD="$OUT/card-a2937-staged.hdv"         # the copy the run actually uses
FAILED=0
MAME_RUNS=0
FIX_PID=""; GW_PID=""; MOCK_PID=""; RELAY_PID=""

cleanup() {
    [ -n "$FIX_PID" ] && kill "$FIX_PID" 2>/dev/null || true
    [ -n "$GW_PID" ] && kill "$GW_PID" 2>/dev/null || true
    [ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null || true
    [ -n "$RELAY_PID" ] && kill "$RELAY_PID" 2>/dev/null || true
    emu_container_cleanup
    sleep 0.3
}
trap cleanup EXIT INT TERM

say() { printf '%s\n' "$@"; }

# marker -> what it proves.  Whole output lines, never the echo of a typed
# command (an unanchored marker once stopped a run on the echo, A2-905).
MARK_NAMES=(boot-prompt boot-ok s01 s02 s03 s04 s05 s06 s07 s08 s09 s10 s11 s12
            s13 s14 s15 s16 part1 n01 n02 n03 n04 net-done x01 x02 x11-done halted)
MARK_RES=('^msh\$ ' '^A2937-BOOT-OK$'
          '^S01$' '^S02$' '^S03$' '^S04$' '^S05$' '^S06$' '^S07$' '^S08$'
          '^S09$' '^S10$' '^S11$' '^S12$' '^S13$' '^S14$' '^S15$' '^S16$'
          '^A2937-PART1-DONE$'
          '^N01$' '^N02$' '^N03$' '^N04$' '^A2937-NET-DONE$'
          '^X01$' '^X02$' '^A2937-X11-DONE$'
          '^System halted -- it is safe to reset\.$')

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
    say "== stage: image pin, ROMs, tools, guest scripts, host self-tests =="
    [ -f "$IMG" ] || { echo "test-a2937-mame: no card at $IMG (run scripts/build-direct-workstation-image.sh once)" >&2; exit 1; }
    local sha
    sha=$(sha256sum "$IMG" | cut -d' ' -f1)
    say "  image: $(stat -c %s "$IMG") B sha256 $sha"
    if [ -n "$PIN" ]; then
        [ "$sha" = "$PIN" ] || { echo "  image pin FAIL (expected $PIN)"; exit 1; }
        say "  image pin PASS"
    fi
    local src=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { src=$c; break; }
    done
    [ -n "$src" ] || { echo "test-a2937-mame: no MAME ROMs (roms/mame/apple2ee)" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    # repo-root-relative: emu-run.sh forwards -rompath into a container that
    # only mounts $ROOT at /work, so a host-absolute path is NOT FOUND
    export MAME_ROMPATH="build/a2937-mame/roms/mame;build/a2937-mame/roms/sliproms"
    mkdir -p "$ROOT/build/tmp" "$ROOT/build/gocache"
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    # always rebuild: a2netgw is the peer this run speaks to, so a binary left
    # from an earlier revision must not answer for it
    GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2GW" ./cmd/a2netgw
    say "  roms staged at $OUT/roms; a2screen + a2minix + a2netgw ready"

    # the card's own tools must be this tree's build, or the run qualifies
    # something else
    local t a b
    for t in msh httpget xsysmon lsslot lsblk sscstat; do
        a=$(sha256sum "build/bin/maux-llvm/$t.bin" 2>/dev/null | cut -d' ' -f1)
        b=$("$A2M" cat "$IMG" "/bin/$t" 2>/dev/null | sha256sum | cut -d' ' -f1)
        if [ -z "$a" ] || [ "$a" != "$b" ]; then
            echo "  /bin/$t on the card is not build/bin/maux-llvm/$t.bin ($a vs $b)"; exit 1
        fi
    done
    say "  card tools match build/bin/maux-llvm (msh httpget xsysmon lsslot lsblk sscstat)"

    # ports: every guest-visible one stays below 32768 (httpget keeps its port
    # in a 16-bit int; a larger one formats negative into the URL, A2-926)
    local mport gport rport xdisp
    mport=$(pick_port 20000 22000) || { echo "no free mock port" >&2; exit 1; }
    gport=$(pick_port 22000 24000) || { echo "no free gateway port" >&2; exit 1; }
    rport=$(pick_port 24000 26000) || { echo "no free relay port" >&2; exit 1; }
    xdisp=$((60 + RANDOM % 20))       # 6060..6079, below the 16-bit cliff
    printf '%s %s %s %s\n' "$mport" "$gport" "$rport" "$xdisp" > "$OUT/a2937.ports"
    for p in "$mport" "$gport" "$rport" "$((6000 + xdisp))"; do
        [ "$p" -lt 32768 ] || { echo "port $p is not below 32768" >&2; exit 1; }
    done
    say "  ports: mock $mport gateway $gport relay $rport xdisp $xdisp"

    sed "s/@MOCKPORT@/$mport/" scripts/a2937-2.msh > "$OUT/a2937-2.msh.staged"
    sed "s/@XDISP@/$xdisp/" scripts/a2937-3.msh > "$OUT/a2937-3.msh.staged"
    grep -q "127.0.0.1:$mport/a2937.bin" "$OUT/a2937-2.msh.staged" || { echo "  mock port substitution failed"; exit 1; }
    grep -q "127.0.0.1:$xdisp" "$OUT/a2937-3.msh.staged" || { echo "  xdisp substitution failed"; exit 1; }

    # the pristine copy is the pin of record; the run uses a second copy that
    # only ever differs from it by the staged /root scripts
    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    "$A2M" put "$CARD" scripts/a2937-1.msh /root/a2937-1.msh --mode 0755 >/dev/null
    "$A2M" put "$CARD" "$OUT/a2937-2.msh.staged" /root/a2937-2.msh --mode 0755 >/dev/null
    "$A2M" put "$CARD" "$OUT/a2937-3.msh.staged" /root/a2937-3.msh --mode 0755 >/dev/null
    say "  staged /root/a2937-{1,2,3}.msh on $(basename "$CARD")"
    "$A2M" cat "$CARD" /root/a2937-1.msh | grep -q 'A2937-PART1-DONE' || { echo "  staged script not readable"; exit 1; }
    "$A2M" cat "$CARD" /root/a2937-2.msh | grep -q "127.0.0.1:$mport" || { echo "  staged script lost the mock port"; exit 1; }
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"

    # host self-tests: the checker on synthetic evidence, the LC map, the
    # mock's payload, and the relay's forwarding -- all at 0 MAME boots
    say "== stage: host self-tests (0 MAME boots) =="
    python3 -I -B scripts/test_check_a2937_captures.py | tail -3
    python3 -I -B scripts/check-lc-map.py
    local tdir="$OUT/selftest" tp
    rm -rf "$tdir"; mkdir -p "$tdir"
    tp=$(pick_port 26000 27000) || { echo "no free self-test port" >&2; exit 1; }
    python3 scripts/a2937-mock-http.py --port "$tp" --payload-out "$tdir/payload.bin" \
        --log "$tdir/mock.log" >"$tdir/mock.out" 2>&1 &
    local mpid=$!
    sleep 0.5
    python3 - "$tp" "$tdir/payload.bin" <<'PY'
import sys, urllib.request
port, want = sys.argv[1], open(sys.argv[2], 'rb').read()
got = urllib.request.urlopen('http://127.0.0.1:%s/a2937.bin' % port, timeout=10).read()
assert got == want, "mock payload mismatch: %d vs %d" % (len(got), len(want))
print("  ok   mock serves the %d-byte payload byte-exact" % len(got))
PY
    kill "$mpid" 2>/dev/null || true; wait "$mpid" 2>/dev/null || true
    python3 - "$tdir" <<'PY'
import socket, subprocess, sys, threading, time, os
d = sys.argv[1]
echo = socket.socket(); echo.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
echo.bind(('127.0.0.1', 0)); echo.listen(1); eport = echo.getsockname()[1]
rport = 26999
def echoer():
    c, _ = echo.accept()
    while True:
        b = c.recv(64)
        if not b: break
        c.sendall(b)
threading.Thread(target=echoer, daemon=True).start()
rel = subprocess.Popen([sys.executable, 'scripts/a2937-relay.py', '--listen', str(rport),
                        '--peer', '127.0.0.1:%d' % eport, '--log', os.path.join(d, 'relay.log')],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(0.5)
c = socket.create_connection(('127.0.0.1', rport), timeout=5)
c.sendall(b'hello'); back = c.recv(16)
assert back == b'hello', back
c.close(); time.sleep(0.4); rel.terminate()
lines = open(os.path.join(d, 'relay.log')).read().splitlines()
assert any(l.split()[1] == 'c2b' for l in lines if len(l.split()) == 3), lines
print("  ok   relay forwards bytes and logs both directions")
PY
    say "  host self-tests done"
}

# The workload.  A2_KEY_DELAY (4300 frames ~ 72 s) covers the boot, so the
# first command lands at an already-running `msh$'; keys typed while a phase
# runs wait in the console buffer and are read when the phase returns.
build_keys() {
    local k=""
    k+=$'\r{w:300}\r{w:300}'
    k+=$'msh /root/a2937-1.msh\r{w:7000}'
    k+=$'msh /root/a2937-2.msh\r{w:8000}'
    k+=$'msh /root/a2937-3.msh\r{w:6000}'
    # sync first, then halt: shutdown prints its message *before* it flushes,
    # and the harness stops the run the instant the last marker is on the
    # glass, so the VALID superblock must already be written
    k+=$'sync\r{w:1000}'
    k+=$'shutdown\r{w:2000}'
    printf '%s' "$k"
}

run() {
    local dir="$OUT/run" cname emu i frame=0
    local mport gport rport xdisp
    read -r mport gport rport xdisp < "$OUT/a2937.ports"
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    mkdir -p "$dir" "$OUT/fixtures" "$OUT/mock"
    rm -rf "$OUT/fixtures"; mkdir -p "$OUT/fixtures"

    # the peers log outside the run dir: emu-run.sh wipes its own -o at start
    "$A2GW" -v -listen "127.0.0.1:$gport" -allow-ping -allow "127.0.0.1/32" \
        >"$OUT/netgw.log" 2>&1 &
    GW_PID=$!
    : > "$OUT/mock.log"
    python3 scripts/a2937-mock-http.py --port "$mport" --payload-out "$OUT/payload.bin" \
        --log "$OUT/mock.log" >"$OUT/mock.out" 2>&1 &
    MOCK_PID=$!
    python3 scripts/playground_mame_fixtures.py --dir "$OUT/fixtures" --xdisp "$xdisp" \
        >"$OUT/fixtures.out" 2>&1 &
    FIX_PID=$!
    sleep 0.8
    kill -0 "$GW_PID" 2>/dev/null || { echo "test-a2937-mame: a2netgw exited (port $gport?)" >&2; cat "$OUT/netgw.log" >&2; exit 1; }
    kill -0 "$MOCK_PID" 2>/dev/null || { echo "test-a2937-mame: mock http exited" >&2; cat "$OUT/mock.out" >&2; exit 1; }
    kill -0 "$FIX_PID" 2>/dev/null || { echo "test-a2937-mame: fixtures exited" >&2; cat "$OUT/fixtures.out" >&2; exit 1; }
    for _ in $(seq 1 50); do [ -f "$OUT/fixtures/ports.json" ] && break; sleep 0.1; done
    [ -f "$OUT/fixtures/ports.json" ] || { echo "test-a2937-mame: fixtures did not start" >&2; exit 1; }
    # MAME connects to the relay, the relay to the gateway
    python3 scripts/a2937-relay.py --listen "$rport" --peer "127.0.0.1:$gport" \
        --log "$OUT/a2937.relay.log" >"$OUT/relay.out" 2>&1 &
    RELAY_PID=$!
    sleep 0.5
    kill -0 "$RELAY_PID" 2>/dev/null || { echo "test-a2937-mame: relay exited" >&2; cat "$OUT/relay.out" >&2; exit 1; }

    local keys; keys=$(build_keys)
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" -o "$dir" -p live
               -N host -P "$rport" -d apple2ee -t 800 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=4300 -e A2_LIVE=1 -e A2_SSC_IRQ=on
               -e "A2_KEYS=$keys")
    say "== run: one boot, smoke + window-1 net + X11 =="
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
    kill "$FIX_PID" 2>/dev/null || true; FIX_PID=""
    kill "$MOCK_PID" 2>/dev/null || true; MOCK_PID=""
    kill "$RELAY_PID" 2>/dev/null || true; RELAY_PID=""
    kill "$GW_PID" 2>/dev/null || true; GW_PID=""
    sleep 0.3
    printf 'frames=%d markers=%d why=%s\n' "$frame" "$next" "${why:-time budget}" >"$dir/summary.txt"
    # host logs and guest files into the run dir (the peers wrote outside it)
    for f in netgw.log mock.log fixtures.out a2937.relay.log payload.bin; do
        cp "$OUT/$f" "$dir/$f" 2>/dev/null || true
    done
    cp "$OUT/fixtures/x11.json" "$dir/x11.json" 2>/dev/null || true
    cp "$OUT/fixtures/ports.json" "$dir/ports.json" 2>/dev/null || true
    cp "$OUT/fixtures/fixtures.log" "$dir/fixtures.log" 2>/dev/null || true
    if [ -f "$dir/disk.hdv" ]; then
        "$A2M" cat "$dir/disk.hdv" /root/a2937-dl1.bin >"$dir/dl1.bin" 2>/dev/null || true
        "$A2M" cat "$dir/disk.hdv" /root/a2937-dl2.bin >"$dir/dl2.bin" 2>/dev/null || true
        "$A2M" cat "$dir/disk.hdv" /var/log/dmesg >"$dir/guest-dmesg.txt" 2>/dev/null || true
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
    python3 "$ROOT/scripts/check-a2937-captures.py" "$dir" 2>&1 | tee "$dir/check.log"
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
    [ "$FAILED" = 0 ] && say "test-a2937-mame: PASS" || say "test-a2937-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-a2937-mame: --stage-only PASS"
    exit 0
fi
run
postrun
score
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-a2937-mame: PASS" || say "test-a2937-mame: FAIL"
[ "$FAILED" = 0 ]
