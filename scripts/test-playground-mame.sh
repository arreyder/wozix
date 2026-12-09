#!/usr/bin/env bash
# A2-679: automated 2-boot headless MAME end-to-end regression suite for every
# tool on the 69-tool playground card.
#
#   scripts/test-playground-mame.sh --stage-only
#       HOST-only preflight (0 MAME runs): build the card, build a2netgw /
#       a2slipd / a2screen, stage the ROMs + the synthetic a2ssc stub, start
#       the loopback fixtures, import the two guest smoke scripts onto a
#       scratch card, verify the acx round trip, and print both MAME commands.
#
#   scripts/test-playground-mame.sh
#       The real 2-boot run (<= 3 MAME runs, per the owner's 2026-12-09
#       authorization). Boot 1 is a2netgw + loopback HTTP/Gopher/Ollama/RFC-868
#       /X11 mock servers; Boot 2 is a2slipd (10.77.0.1 <-> 10.77.0.2). Both
#       boots capture 80-column screens continuously and print a per-tool
#       PASS/FAIL scorecard. It leaves 0 lab containers running.
#
# Evidence (full run): $OUT/run1/{transcript.txt,snaps/,fixtures/} and
# $OUT/run2/..., plus $OUT/scorecard.txt.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

export GOFLAGS="${GOFLAGS:--buildvcs=false}"
ACX="$ROOT/toolchains/.install/bin/acx"
A2SCREEN="$ROOT/build/tools/a2screen"
A2NETGW="$ROOT/build/tools/a2netgw"
A2SLIPD="$ROOT/build/tools/a2slipd"
A2MINIX="$ROOT/build/tools/a2minix"
CARD="$ROOT/build/disks/maux-playground-card.hdv"

STAGE=0
ONLY=0
COMBINED=0
for a in "$@"; do
    case "$a" in
        --stage-only) STAGE=1 ;;
        --combined) COMBINED=1 ;;
        --only=*) ONLY=${a#--only=} ;;
        -h|--help) sed -n '2,25p' "$0"; exit 0 ;;
        *) echo "test-playground-mame: unknown argument '$a'" >&2; exit 2 ;;
    esac
done
case "$ONLY" in 0|1|2) ;; *) echo "test-playground-mame: --only must be 1 or 2" >&2; exit 2 ;; esac

MAME_RUNS=0
FIX_PID=""
GW_PID=""
SLIP_PID=""
RELAY_PID=""
WORK=""
# Extra harness env for the next run_boot (A2-682: the SLIP boot needs
# A2_SSC_FOLLOW_BAUD=2 so MAME's null modem tracks the 6551 the way a host
# with no rate of its own must; the tap also logs the control-register write
# netd now makes, in result.json's baud_changes).
RUN_EXTRA_ENV=()

cleanup() {
    [[ -n $FIX_PID ]] && kill "$FIX_PID" 2>/dev/null || true
    [[ -n $GW_PID ]] && kill "$GW_PID" 2>/dev/null || true
    [[ -n $SLIP_PID ]] && kill "$SLIP_PID" 2>/dev/null || true
    [[ -n $RELAY_PID ]] && kill "$RELAY_PID" 2>/dev/null || true
    # any MAME container this suite started
    docker ps -q --filter ancestor=apple2-lab:dev 2>/dev/null | xargs -r docker kill >/dev/null 2>&1 || true
    sleep 0.3
}
trap cleanup EXIT INT TERM

say() { printf '%s\n' "$@"; }

# ---------------------------------------------------------------- 1. inputs
say "== 1. build the playground card + host tools =="
# Always rebuild: the `[[ ! -f $CARD ]]` guard reused a card from an earlier
# revision, so the suite tested guests that were not in the tree (A2-683: the
# netd loop and WM_NAME fixes never reached the runs).
bash scripts/build-playground-card.sh --stage-only >"$ROOT/build/reports/playground-card.log" 2>&1 ||
    { echo "test-playground-mame: card build failed (see build/reports/playground-card.log)" >&2; exit 1; }
say "  card: $CARD $(stat -c %s "$CARD") B sha256 $(sha256sum "$CARD" | cut -d' ' -f1)"
for t in a2netgw a2slipd a2screen a2minix; do
    # Always rebuild: the previous check was `[[ -x ]] || go build`, so a
    # binary left from an earlier revision was reused and the suite tested
    # code that was not in the tree (A2-682: the slipbridge out-of-band fix
    # never ran).
    go build -o "$ROOT/build/tools/$t" "./cmd/$t"
    say "  build/tools/$t: $(stat -c %s "$ROOT/build/tools/$t") B"
done

# ROMs: the repo's roms/ is populated by bootstrap and is not committed, so
# stage a copy under build/ (mounted at /work, so the container can see it).
ROMSRC=""
for c in "$ROOT/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
    [[ -d $c/apple2ee ]] && { ROMSRC=$c; break; }
done
[[ -n $ROMSRC ]] || { echo "test-playground-mame: no MAME ROMs found (roms/mame/apple2ee)" >&2; exit 1; }
rm -rf "$ROOT/build/roms"
mkdir -p "$ROOT/build/roms"
cp -a "$ROMSRC" "$ROOT/build/roms/mame"
say "  roms: $ROMSRC -> build/roms/mame ($(du -sh "$ROOT/build/roms/mame" | cut -f1))"
# A2-680: a2screen decodes the 80-column snapshots with the video ROM. Point
# it at the staged copy -- the worktree's own roms/ is not populated on a
# fresh checkout, and the old default silently produced an empty transcript.
A2SCREEN_FONT="$ROOT/build/roms/mame/apple2ee/342-0265-a.chr"
[[ -f $A2SCREEN_FONT ]] || { echo "test-playground-mame: no video ROM at $A2SCREEN_FONT" >&2; exit 1; }

# Synthetic a2ssc 341-0065-a stub for -sl2 ssc (the real ROM is not dumped).
mkdir -p "$ROOT/build/sliproms/a2ssc"
python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$ROOT"'/build/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
say "  a2ssc stub: build/sliproms/a2ssc/341-0065-a.bin"
export MAME_ROMPATH="build/roms/mame;build/sliproms"

# ---------------------------------------------------------------- 2. scratch
mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/playground-mame.XXXXXX")
say "== 2. scratch: $WORK =="

# ---------------------------------------------------------------- 3. fixtures
say "== 3. loopback fixtures (127.0.0.1, zero Internet) =="
XDISP=$(( 60 + RANDOM % 30 ))
python3 scripts/playground_mame_fixtures.py --dir "$WORK/fixtures" --xdisp "$XDISP" &
FIX_PID=$!
for _ in $(seq 1 50); do [[ -f $WORK/fixtures/ports.json ]] && break; sleep 0.1; done
[[ -f $WORK/fixtures/ports.json ]] || { echo "test-playground-mame: fixtures did not start" >&2; exit 1; }
HTTP_PORT=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["http"])' "$WORK/fixtures/ports.json")
GOPHER_PORT=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["gopher"])' "$WORK/fixtures/ports.json")
OLLAMA_PORT=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["ollama"])' "$WORK/fixtures/ports.json")
TIME_PORT=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["time"])' "$WORK/fixtures/ports.json")
say "  http=$HTTP_PORT gopher=$GOPHER_PORT ollama=$OLLAMA_PORT time=$TIME_PORT x11=:$XDISP"

# ---------------------------------------------------------------- 4. stage scripts
say "== 4. guest smoke scripts onto a scratch card =="
sed -e "s/@HTTP_PORT@/$HTTP_PORT/g" -e "s/@GOPHER_PORT@/$GOPHER_PORT/g" \
    -e "s/@OLLAMA_PORT@/$OLLAMA_PORT/g" -e "s/@TIME_PORT@/$TIME_PORT/g" \
    -e "s/@XDISP@/$XDISP/g" scripts/playground-smoke1.msh > "$WORK/smoke1.msh"
cp scripts/playground-smoke2.msh "$WORK/smoke2.msh"
cp "$CARD" "$WORK/card.hdv"
"$ACX" import -f -d "$WORK/card.hdv" --raw -t TXT -a 0 --dir=BIN -n SMOKE1 "$WORK/smoke1.msh" >/dev/null
"$ACX" import -f -d "$WORK/card.hdv" --raw -t TXT -a 0 --dir=BIN -n SMOKE2 "$WORK/smoke2.msh" >/dev/null
"$ACX" export --raw -d "$WORK/card.hdv" -o "$WORK/smoke1.out" BIN/SMOKE1 >/dev/null
cmp -s "$WORK/smoke1.out" "$WORK/smoke1.msh" || { echo "test-playground-mame: SMOKE1 import/export mismatch" >&2; exit 1; }
for f in "$WORK/smoke1.msh" "$WORK/smoke2.msh"; do
    sz=$(stat -c %s "$f")
    (( sz <= 2200 )) || { echo "test-playground-mame: $f is $sz B; the msh script buffer caps near 2.5 KiB (limit 2200)" >&2; exit 1; }
done
say "  smoke scripts: smoke1 $(stat -c %s "$WORK/smoke1.msh") B, smoke2 $(stat -c %s "$WORK/smoke2.msh") B (<=2200)"
say "  SMOKE1/SMOKE2 staged and byte-verified on $WORK/card.hdv"

# A2-716: pull the guest's untruncated smoke log out of the boot's card copy.
# run_boot keeps the emulated disk at $out/disk.hdv; the log lives on Minix
# unit 2 (card block 65536) at /SMOKE{1,2}.LOG.
guest_log() { # rundir guest-filename
    local r=$1 n=$2
    [[ -f $r/disk.hdv ]] || { say "  $r/guest.log: no disk.hdv"; return 0; }
    dd if="$r/disk.hdv" of="$r/unit2.img" bs=512 skip=65536 count=65536 status=none 2>/dev/null
    # the guest's file path keeps the console's bit-7/CR encoding; strip both
    "$A2MINIX" cat "$r/unit2.img" "/$n" 2>/dev/null | tr '\200-\377' '\000-\177' | tr '\r' '\n' > "$r/guest.log" || true
    if [[ -s $r/guest.log ]]; then
        say "  $r/guest.log: $(wc -c <"$r/guest.log") B, last: $(tail -1 "$r/guest.log" 2>/dev/null)"
    else
        say "  $r/guest.log: extraction failed"
    fi
}

# ---------------------------------------------------------------- 5. run boots
run_boot() {
    local img=$1 out=$2 profile=$3 port=$4 keys=$5 sentinel=$6 secs=$7
    local switch_sentinel=${8:-} switch_file=${9:-}
    scripts/emu-run.sh -i "$img" -o "$out" -p "$profile" -N host -P "$port" -d apple2ee \
        -t "$secs" -e A2_CAPS=off -e A2_KEY_DELAY=2400 -e A2_LIVE=1 -e "A2_KEYS=${keys}" \
        "${RUN_EXTRA_ENV[@]}" \
        >"$out.emu.log" 2>&1 &
    local pid=$! n=0 start
    sleep 1
    mkdir -p "$out/ctl" "$out/snaps"
    : > "$out/transcript.txt"
    start=$(date +%s)
    while kill -0 "$pid" 2>/dev/null; do
        if (( $(date +%s) - start > secs / 4 + 120 )); then break; fi
        mkdir -p "$out/ctl" "$out/snaps"
        touch "$out/ctl/snap"
        local i
        for i in $(seq 1 200); do [[ -f $out/ctl/snap.done ]] && break; sleep 0.05; done
        if [[ -f $out/ctl/snap.done ]]; then
            rm -f "$out/ctl/snap.done"
            local png
            for png in $(ls -t "$out"/*.png 2>/dev/null || true); do
                n=$((n + 1))
                mv "$png" "$out/snaps/$(printf '%05d' "$n").png"
                "$A2SCREEN" -font "$A2SCREEN_FONT" "$out/snaps/$(printf '%05d' "$n").png" >>"$out/transcript.txt" 2>/dev/null || true
            done
        fi
        if [[ -n $switch_sentinel && -n $switch_file && ! -f $switch_file ]] &&
           grep -q "$switch_sentinel" "$out/transcript.txt" 2>/dev/null; then
            touch "$switch_file"
        fi
        if grep -q "$sentinel" "$out/transcript.txt" 2>/dev/null; then break; fi
    done
    touch "$out/ctl/exit" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    local shots
    shots=$(ls "$out/snaps" 2>/dev/null | wc -l)
    say "  $out: $shots 80-col captures"
}

if ((STAGE)); then
    say "== 5. MAME commands (not run: --stage-only) =="
    if ((COMBINED)); then
        say "  combined (1 MAME run): MAME_ROMPATH=$MAME_ROMPATH scripts/emu-run.sh -i $WORK/card.hdv -o $WORK/runc -p live -N host -P <relay> -d apple2ee -t 260 -e A2_LIVE=1 -e A2_KEYS='msh /bin/SMOKE1; echo PEER-SWITCH; sleep 8; msh /bin/SMOKE2\\r'"
    else
        say "  boot 1: MAME_ROMPATH=$MAME_ROMPATH scripts/emu-run.sh -i $WORK/card.hdv -o $WORK/run1 -p live -N host -P <a2netgw> -d apple2ee -t 900 -e A2_LIVE=1 -e A2_KEYS='msh /bin/SMOKE1\\r'"
        say "  boot 2: MAME_ROMPATH=$MAME_ROMPATH scripts/emu-run.sh -i $WORK/card.hdv -o $WORK/run2 -p live -N host -P <a2slipd> -d apple2ee -t 600 -e A2_LIVE=1 -e A2_KEYS='msh /bin/SMOKE2\\r'"
    fi
    say "test-playground-mame: --stage-only PASS (0 MAME invocations)"
    exit 0
fi

# --- combined: one MAME run, relay swaps a2netgw -> a2slipd mid-boot
if ((COMBINED)); then
    say "== 5. combined boot: a2netgw -> relay -> a2slipd (1 MAME run) =="
    GWPORT=$(( 20000 + RANDOM % 20000 ))
    SLIPPORT=$(( 20000 + RANDOM % 20000 ))
    RELAYPORT=$(( 20000 + RANDOM % 20000 ))
    "$A2NETGW" -listen "127.0.0.1:$GWPORT" -allow-ping -allow 127.0.0.1/32 >"$WORK/netgw.log" 2>&1 & GW_PID=$!
    "$A2SLIPD" -listen "127.0.0.1:$SLIPPORT" >"$WORK/slipd.log" 2>&1 & SLIP_PID=$!
    sleep 0.4
    kill -0 "$GW_PID" 2>/dev/null || { echo "test-playground-mame: a2netgw exited" >&2; exit 1; }
    kill -0 "$SLIP_PID" 2>/dev/null || { echo "test-playground-mame: a2slipd exited" >&2; exit 1; }
    python3 scripts/playground-mame-relay.py --listen "$RELAYPORT" \
        --a "127.0.0.1:$GWPORT" --b "127.0.0.1:$SLIPPORT" \
        --switch-file "$WORK/switch" >"$WORK/relay.log" 2>&1 & RELAY_PID=$!
    say "  a2netgw :$GWPORT  a2slipd :$SLIPPORT  relay :$RELAYPORT"
    sleep 0.4
    cp "$WORK/card.hdv" "$WORK/cardc.hdv"
    MAME_RUNS=$((MAME_RUNS + 1))
    run_boot "$WORK/cardc.hdv" "$WORK/runc" live "$RELAYPORT" \
        $'msh /bin/SMOKE1; echo PEER-SWITCH; sleep 8; msh /bin/SMOKE2\r' "SMOKE2-DONE" 400 \
        "PEER-SWITCH" "$WORK/switch"
    guest_log "$WORK/runc" SMOKE1.LOG
    guest_log "$WORK/runc" SMOKE2.LOG
    kill "$GW_PID" "$SLIP_PID" "$RELAY_PID" 2>/dev/null || true
    GW_PID=""; SLIP_PID=""; RELAY_PID=""
fi

# --- boot 1: a2netgw + fixtures
if [[ $ONLY != 2 && $COMBINED == 0 ]]; then
say "== 5. boot 1: a2netgw + loopback fixtures =="
GWPORT=$(( 20000 + RANDOM % 20000 ))
"$A2NETGW" -listen "127.0.0.1:$GWPORT" -allow-ping -allow 127.0.0.1/32 >"$WORK/netgw.log" 2>&1 &
GW_PID=$!
sleep 0.4
kill -0 "$GW_PID" 2>/dev/null || { echo "test-playground-mame: a2netgw exited (port $GWPORT?)" >&2; exit 1; }
say "  a2netgw pid $GW_PID on 127.0.0.1:$GWPORT"
cp "$WORK/card.hdv" "$WORK/card1.hdv"
MAME_RUNS=$((MAME_RUNS + 1))
run_boot "$WORK/card1.hdv" "$WORK/run1" live "$GWPORT" $'msh /bin/SMOKE1\r' "SMOKE1-DONE" 900
guest_log "$WORK/run1" SMOKE1.LOG
kill "$GW_PID" 2>/dev/null || true; GW_PID=""
fi

# --- boot 2: a2slipd
if [[ $ONLY != 1 && $COMBINED == 0 ]]; then
say "== 6. boot 2: a2slipd zero-root peer =="
SLIPPORT=$(( 20000 + RANDOM % 20000 ))
"$A2SLIPD" -listen "127.0.0.1:$SLIPPORT" >"$WORK/slipd.log" 2>&1 &
SLIP_PID=$!
sleep 0.4
kill -0 "$SLIP_PID" 2>/dev/null || { echo "test-playground-mame: a2slipd exited (port $SLIPPORT?)" >&2; exit 1; }
say "  a2slipd pid $SLIP_PID on 127.0.0.1:$SLIPPORT (10.77.0.1 <-> 10.77.0.2)"
cp "$WORK/card.hdv" "$WORK/card2.hdv"
MAME_RUNS=$((MAME_RUNS + 1))
RUN_EXTRA_ENV=(-e A2_SSC_FOLLOW_BAUD=2)
run_boot "$WORK/card2.hdv" "$WORK/run2" live "$SLIPPORT" $'msh /bin/SMOKE2\r' "SMOKE2-DONE" 600
guest_log "$WORK/run2" SMOKE2.LOG
RUN_EXTRA_ENV=()
kill "$SLIP_PID" 2>/dev/null || true; SLIP_PID=""
fi

# ---------------------------------------------------------------- 7. scorecard
say "== 7. scorecard =="
SCORE="$WORK/scorecard.txt"
: > "$SCORE"
pass=0; fail=0
score() { # name transcript smoke-tag
    local name=$1 t=$2 tag=${3:-SMOKE}
    if grep -q "$tag PASS $name\b" "$t" 2>/dev/null; then
        echo "PASS $name" >>"$SCORE"; pass=$((pass + 1))
    else
        echo "FAIL $name" >>"$SCORE"; fail=$((fail + 1))
    fi
}
if ((COMBINED)); then
    T1="$WORK/runc/transcript.txt"
    T2="$T1"
else
    T1="$WORK/run1/transcript.txt"
    T2="$WORK/run2/transcript.txt"
fi
mkdir -p "$WORK/run1" "$WORK/run2" "$WORK/runc"
touch "$T1" "$T2" 2>/dev/null || true
for name in clear hostname lsslot lsblk sscstat ramtest blkbench mktemp banner \
            fortune jq bc utime iotop sysmon service crontab free vmstat stat \
            ping host nc timesync httpget gopher ask xhello xsysmon; do
    [[ $ONLY == 2 ]] && continue
    score "$name" "$T1" SMOKE1
done
for name in netd netd.probe netd.conf netd.stat netd.req ifconfig route ping nslookup a2dump linkmon rw rw-rm; do
    [[ $ONLY == 1 ]] && continue
    score "$name" "$T2" SMOKE2
done

# host-side semantic checks (independent of the guest's own verdict)
host_note() { echo "$2 $1" >>"$SCORE"; if [[ $2 == PASS ]]; then pass=$((pass + 1)); else fail=$((fail + 1)); fi; }
if [[ $ONLY != 2 ]]; then
    rtt=$(grep -oE 'time=[0-9]+ ms' "$T1" 2>/dev/null | grep -oE '[0-9]+' | sort -n | tail -1 || true)
    if [[ -n $rtt && $rtt -lt 500 ]]; then host_note "ping-rtt<500ms (max=${rtt}ms)" PASS; else host_note "ping-rtt<500ms (max=${rtt:-none})" FAIL; fi
    if grep -q '127.0.0.1' "$T1" 2>/dev/null; then host_note "host-full-ip" PASS; else host_note "host-full-ip" FAIL; fi
    X11="$WORK/fixtures/x11.json"
    if python3 - "$X11" <<'PY'
import json,sys
d=json.load(open(sys.argv[1]))
ids=d["create_window"]+d["map_window"]+d["create_gc"]
ok=d["create_window"] and d["map_window"] and ids and all(i>=0x00400000 for i in ids) and d["bad_ids"]==0
sys.exit(0 if ok else 1)
PY
    then host_note "x11-32bit-ids+map (0 errors)" PASS; else host_note "x11-32bit-ids+map (0 errors)" FAIL; fi
    # What the console must show for the two X11 tools and the sysmon
    # dashboard (A2-680: they run on the console because msh's command
    # substitution truncated their later lines).
    for pat in "XHELLO OK" "XSYSMON OK" "UPTIME"; do
        if grep -q "$pat" "$T1" 2>/dev/null; then host_note "transcript:$pat" PASS; else host_note "transcript:$pat" FAIL; fi
    done
fi
nf=0
[[ $ONLY != 2 ]] && nf=$((nf + $(grep -c 'SMOKE1 FAIL' "$T1" 2>/dev/null || true)))
[[ $ONLY != 1 ]] && nf=$((nf + $(grep -c 'SMOKE2 FAIL' "$T2" 2>/dev/null || true)))
if [[ $ONLY != 1 ]]; then
    # A2-683: the guest's SLIP peer must be reachable, and a2slipd's counters
    # are the only end-to-end proof that frames decoded (Boot 2's tools report
    # their own verdicts, but a2slipd is the other end of the wire). A2-682's
    # FOLLOW_BAUD-tap check is gone: the tap never fired even though the guest
    # did program the 6551, so it could not pass for any reason but its own.
    if grep -qE 'frames=[0-9]+ rx=[1-9]' "$WORK/slipd.log" 2>/dev/null; then
        host_note "boot2:a2slipd-decoded-frames" PASS
    else
        host_note "boot2:a2slipd-decoded-frames (no rx)" FAIL
    fi
    if ! grep -qE 'crc=[1-9]' "$WORK/slipd.log" 2>/dev/null; then
        host_note "boot2:a2slipd-crc=0" PASS
    else
        host_note "boot2:a2slipd-crc=0" FAIL
    fi
fi
if [[ $nf -eq 0 ]]; then host_note "no-guest-FAIL-lines" PASS; else host_note "no-guest-FAIL-lines" FAIL; fi

cat "$SCORE"
say "== MAME runs: $MAME_RUNS of 3 =="
say "== containers left: $(docker ps -q --filter ancestor=apple2-lab:dev 2>/dev/null | wc -l) =="
say "== evidence: $WORK =="
if ((fail == 0)); then
    say "test-playground-mame: PASS ($pass checks)"
else
    say "test-playground-mame: FAIL ($fail of $((pass + fail)) checks)"
    exit 1
fi
