#!/usr/bin/env bash
# A2-723: Boot 3 --ppp headless MAME harness for the native PPP/TCP path:
# guest pppnetd (slim 65C02 build) <-> host a2slipd -ppp over the emulated
# SSC serial link. Mirrors scripts/test-playground-mame.sh Boot 2 wiring;
# that script (Boot 1 a2netgw / Boot 2 a2slipd-SLIP) is untouched.
#
#   scripts/test-pppnetd-mame.sh --stage-only
#       HOST-only preflight (0 MAME, 0 Docker launches): build the
#       playground card, build a2slipd, stage ROMs + the synthetic a2ssc
#       stub, import SMOKE3 onto a scratch card, verify the <=2200 B size
#       cap and the acx round trip, and print the exact MAME command.
#
#   scripts/test-pppnetd-mame.sh
#       The real run (1 MAME run): a2slipd -ppp on loopback is the PPP
#       peer and the TCP endpoint itself (echo=7, daytime=13, HTTP=80,
#       closed-port RST -- the same services scripts/test-pppnetd-e2e.sh
#       proves on HOST). SMOKE3 checks the guest side end to end.
#
# Evidence: $WORK/run3/{transcript.txt,snaps/}, $WORK/guest.log,
# $WORK/scorecard.txt, $WORK/slipd.log.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

export GOFLAGS="${GOFLAGS:--buildvcs=false}"
ACX="$ROOT/toolchains/.install/bin/acx"
A2SCREEN="$ROOT/build/tools/a2screen"
A2SLIPD="$ROOT/build/tools/a2slipd"
A2MINIX="$ROOT/build/tools/a2minix"
CARD="$ROOT/build/disks/maux-playground-card.hdv"

STAGE=0
for a in "$@"; do
    case "$a" in
        --stage-only) STAGE=1 ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "test-pppnetd-mame: unknown argument '$a'" >&2; exit 2 ;;
    esac
done

MAME_RUNS=0
SLIP_PID=""
WORK=""
cleanup() {
    [[ -n $SLIP_PID ]] && kill "$SLIP_PID" 2>/dev/null || true
    # Full runs only: sweep any MAME container this suite started.
    if (( ! STAGE )); then
        docker ps -q --filter ancestor=apple2-lab:dev 2>/dev/null | xargs -r docker kill >/dev/null 2>&1 || true
    fi
    sleep 0.3
}
trap cleanup EXIT INT TERM

say() { printf '%s\n' "$@"; }

# ---------------------------------------------------------------- 1. inputs
say "== 1. build the playground card + host tools =="
bash scripts/build-playground-card.sh --stage-only >"$ROOT/build/reports/playground-card.log" 2>&1 ||
    { echo "test-pppnetd-mame: card build failed (see build/reports/playground-card.log)" >&2; exit 1; }
say "  card: $CARD $(stat -c %s "$CARD") B sha256 $(sha256sum "$CARD" | cut -d' ' -f1)"
for t in a2slipd a2screen a2minix; do
    go build -o "$ROOT/build/tools/$t" "./cmd/$t"
    say "  build/tools/$t: $(stat -c %s "$ROOT/build/tools/$t") B"
done

ROMSRC=""
for c in "$ROOT/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
    [[ -d $c/apple2ee ]] && { ROMSRC=$c; break; }
done
[[ -n $ROMSRC ]] || { echo "test-pppnetd-mame: no MAME ROMs found (roms/mame/apple2ee)" >&2; exit 1; }
rm -rf "$ROOT/build/roms"
mkdir -p "$ROOT/build/roms"
cp -a "$ROMSRC" "$ROOT/build/roms/mame"
say "  roms: $ROMSRC -> build/roms/mame ($(du -sh "$ROOT/build/roms/mame" | cut -f1))"
A2SCREEN_FONT="$ROOT/build/roms/mame/apple2ee/342-0265-a.chr"
[[ -f $A2SCREEN_FONT ]] || { echo "test-pppnetd-mame: no video ROM at $A2SCREEN_FONT" >&2; exit 1; }

mkdir -p "$ROOT/build/sliproms/a2ssc"
python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$ROOT"'/build/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
say "  a2ssc stub: build/sliproms/a2ssc/341-0065-a.bin"
export MAME_ROMPATH="build/roms/mame;build/sliproms"

# ---------------------------------------------------------------- 2. scratch
mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/pppnetd-mame.XXXXXX")
say "== 2. scratch: $WORK =="

# ---------------------------------------------------------------- 3. smoke3
say "== 3. guest SMOKE3 onto a scratch card =="
cp scripts/playground-smoke3.msh "$WORK/smoke3.msh"
cp "$CARD" "$WORK/card.hdv"
"$ACX" import -f -d "$WORK/card.hdv" --raw -t TXT -a 0 --dir=BIN -n SMOKE3 "$WORK/smoke3.msh" >/dev/null
"$ACX" export --raw -d "$WORK/card.hdv" -o "$WORK/smoke3.out" BIN/SMOKE3 >/dev/null
cmp -s "$WORK/smoke3.out" "$WORK/smoke3.msh" || { echo "test-pppnetd-mame: SMOKE3 import/export mismatch" >&2; exit 1; }
sz=$(stat -c %s "$WORK/smoke3.msh")
(( sz <= 2200 )) || { echo "test-pppnetd-mame: smoke3.msh is $sz B (limit 2200)" >&2; exit 1; }
say "  smoke3: $sz B (<=2200), SMOKE3 staged and byte-verified on $WORK/card.hdv"
# The staged card must carry the slim pppnetd: export BIN/PPPNETD and
# compare against the cross-built binary (builder already byte-verifies
# every tool; this guards the scratch-copy step).
"$ACX" export --raw -d "$WORK/card.hdv" -o "$WORK/pppnetd.out" BIN/PPPNETD >/dev/null
cmp -s "$WORK/pppnetd.out" "$ROOT/build/bin/maux-llvm/pppnetd.bin" ||
    { echo "test-pppnetd-mame: BIN/PPPNETD differs from build/bin/maux-llvm/pppnetd.bin" >&2; exit 1; }
say "  BIN/PPPNETD byte-identical to build/bin/maux-llvm/pppnetd.bin ($(stat -c %s "$WORK/pppnetd.out") B)"

guest_log() { # rundir guest-filename outfile
    local r=$1 n=$2 o=$3
    [[ -f $r/disk.hdv ]] || { say "  $r: no disk.hdv"; return 0; }
    dd if="$r/disk.hdv" of="$r/unit2.img" bs=512 skip=65536 count=65536 status=none 2>/dev/null
    "$A2MINIX" cat "$r/unit2.img" "/$n" 2>/dev/null | tr '\200-\377' '\000-\177' | tr '\r' '\n' > "$o" || true
    if [[ -s $o ]]; then
        say "  guest log: $o ($(wc -c <"$o") B, last: $(tail -1 "$o" 2>/dev/null))"
    else
        say "  guest log extraction failed ($o empty)"
    fi
}

run_boot() {
    local img=$1 out=$2 profile=$3 port=$4 keys=$5 sentinel=$6 secs=$7
    scripts/emu-run.sh -i "$img" -o "$out" -p "$profile" -N host -P "$port" -d apple2ee \
        -t "$secs" -e A2_CAPS=off -e A2_KEY_DELAY=2400 -e A2_LIVE=1 -e "A2_KEYS=${keys}" \
        -e A2_SSC_FOLLOW_BAUD=2 \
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
        if grep -q "$sentinel" "$out/transcript.txt" 2>/dev/null; then break; fi
    done
    touch "$out/ctl/exit" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    local shots
    shots=$(ls "$out/snaps" 2>/dev/null | wc -l)
    say "  $out: $shots 80-col captures"
}

SLIPPORT=$(( 20000 + RANDOM % 20000 ))

if ((STAGE)); then
    say "== 4. MAME command (not run: --stage-only) =="
    say "  boot 3: MAME_ROMPATH=$MAME_ROMPATH scripts/emu-run.sh -i $WORK/card.hdv -o $WORK/run3 -p live -N host -P <a2slipd-ppp:$SLIPPORT> -d apple2ee -t 600 -e A2_LIVE=1 -e A2_SSC_FOLLOW_BAUD=2 -e A2_KEYS='msh /bin/SMOKE3\\r'"
    say "  peer: $A2SLIPD -ppp -listen 127.0.0.1:$SLIPPORT"
    say "test-pppnetd-mame: --stage-only PASS (0 MAME invocations, 0 Docker launches)"
    exit 0
fi

# ---------------------------------------------------------------- 4. boot 3
say "== 4. boot 3: a2slipd -ppp + guest pppnetd =="
"$A2SLIPD" -ppp -listen "127.0.0.1:$SLIPPORT" >"$WORK/slipd.log" 2>&1 &
SLIP_PID=$!
sleep 0.4
kill -0 "$SLIP_PID" 2>/dev/null || { echo "test-pppnetd-mame: a2slipd -ppp exited" >&2; exit 1; }
say "  a2slipd -ppp pid $SLIP_PID on 127.0.0.1:$SLIPPORT (10.77.0.1 <-> 10.77.0.2)"
cp "$WORK/card.hdv" "$WORK/card3.hdv"
MAME_RUNS=$((MAME_RUNS + 1))
run_boot "$WORK/card3.hdv" "$WORK/run3" live "$SLIPPORT" $'msh /bin/SMOKE3\r' "SMOKE3-DONE" 600
guest_log "$WORK/run3" SMOKE3.LOG "$WORK/guest.log"
kill "$SLIP_PID" 2>/dev/null || true; SLIP_PID=""

# ---------------------------------------------------------------- 5. scorecard
say "== 5. scorecard =="
SCORE="$WORK/scorecard.txt"
: > "$SCORE"
pass=0; fail=0
score() { # name
    local name=$1
    if grep -q "SMOKE3 PASS $name\b" "$WORK/run3/transcript.txt" 2>/dev/null ||
       grep -q "SMOKE3 PASS $name\b" "$WORK/guest.log" 2>/dev/null; then
        echo "PASS $name" >>"$SCORE"; pass=$((pass + 1))
    else
        echo "FAIL $name" >>"$SCORE"; fail=$((fail + 1))
    fi
}
for name in pppnetd.probe pppnetd.conf ping httpget nc.echo nc.daytime nc.rst \
            pppnetd.stat ifconfig; do
    score "$name"
done
host_note() { echo "$2 $1" >>"$SCORE"; if [[ $2 == PASS ]]; then pass=$((pass + 1)); else fail=$((fail + 1)); fi; }
if grep -q "connected" "$WORK/slipd.log" 2>/dev/null; then
    host_note "boot3:peer-connected" PASS
else
    host_note "boot3:peer-connected" FAIL
fi
if ! grep -qE 'crc=[1-9]' "$WORK/slipd.log" 2>/dev/null; then
    host_note "boot3:peer-crc=0" PASS
else
    host_note "boot3:peer-crc=0" FAIL
fi
nf=$(grep -c 'SMOKE3 FAIL' "$WORK/run3/transcript.txt" 2>/dev/null || true)
nf=$((nf + $(grep -c 'SMOKE3 FAIL' "$WORK/guest.log" 2>/dev/null || true)))
if [[ $nf -eq 0 ]]; then host_note "no-guest-FAIL-lines" PASS; else host_note "no-guest-FAIL-lines" FAIL; fi

cat "$SCORE"
say "== MAME runs: $MAME_RUNS of 3 =="
say "== containers left: $(docker ps -q --filter ancestor=apple2-lab:dev 2>/dev/null | wc -l) =="
say "== evidence: $WORK =="
if ((fail == 0)); then
    say "test-pppnetd-mame: PASS ($pass checks)"
else
    say "test-pppnetd-mame: FAIL ($fail of $((pass + fail)) checks)"
    exit 1
fi
