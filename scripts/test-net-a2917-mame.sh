#!/usr/bin/env bash
# A2-917: one-boot headless MAME qualification of the direct Minix
# networking stack on the unified workstation card (a2-912 @ 3c82394):
# guest pppnetd (slim 65C02 build, -DA2_CHECKSUM_ASM) <-> host
# a2slipd -ppp over the emulated slot-2 SSC, exercising the 65C02 CRC-16
# FCS on every PPP frame and the 65C02 IPv4 checksum on every packet.
#
#   scripts/test-net-a2917-mame.sh --stage-only
#       HOST-only preflight (0 MAME, 0 Docker launches): build the tools,
#       stage ROMs + the synthetic a2ssc stub, copy the card, stage
#       /root/net-a2917.msh and read it back with a2minix cat, print the
#       exact MAME command.
#
#   scripts/test-net-a2917-mame.sh
#       The real run (1 MAME boot): a2slipd -ppp is the peer (10.77.0.1
#       <-> 10.77.0.2, echo=7, daytime=13, HTTP=80, closed-port RST) and
#       the guest script drives pppnetd, ping, httpget, nc and the state
#       files.  The run stops on the shutdown halt; the peer's exit stats
#       line lands in slipd.log.
#
#   scripts/test-net-a2917-mame.sh --check-only
#       Re-score the retained captures at 0 MAME boots.
#
# Evidence: $WORK/{card.hdv,staged.msh,slipd.log,ppp.pcap,emu.log},
# $WORK/run1/{transcript.txt,snaps/,markers.log,timing.log,scorecard.txt}.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1

# A2-957: the card under test is not always this tree's own build.  The
# wrapper pins the source (a candidate card from another worktree, copied to
# scratch) and names it here; the default is unchanged.
CARD="${A2917_CARD:-$ROOT/build/disks/maux-direct-workstation.hdv}"
CHECK="$ROOT/scripts/check-a2917-captures.py"
WORK="$ROOT/build/a2917-mame"
A2SLIPD="$ROOT/build/tools/a2slipd"
A2SCREEN="$ROOT/build/tools/a2screen"
A2MINIX="$ROOT/build/tools/a2minix"
FONT="$ROOT/build/roms/mame/apple2ee/342-0265-a.chr"
SENTINEL='System halted -- it is safe to reset\.'

STAGE=0; CHECKONLY=0; MODE=ppp
for a in "$@"; do
    case "$a" in
        --stage-only) STAGE=1 ;;
        --check-only) CHECKONLY=1 ;;
        --slip) MODE=slip ;;
        --ppp) MODE=ppp ;;
        -h|--help) sed -n '2,24p' "$0"; exit 0 ;;
        *) echo "test-net-a2917-mame: unknown argument '$a'" >&2; exit 2 ;;
    esac
done
# A2-917: --slip runs netd (SLIP) instead of pppnetd.  The old "dead by
# construction" note is stale: A2-922 (5e669bd) landed the xport_poll fix in
# this tree and the card's /bin/pppnetd matches the current build.  A2-943
# adds A2_SSC_FLOW=2:rts: the 6551's RTS/CTS is what gates a burst peer like
# a2slipd -- without it the single-byte 6551 overruns and frames arrive
# CRC-broken (the launcher scripts/play-maux.sh passes exactly this flag;
# direct-ssc.lua does the same job for its interactive session).
if [[ $MODE == slip ]]; then
    GUEST="$ROOT/scripts/net-a2917-slip.msh"
    PEER_ARGS=()
else
    GUEST="$ROOT/scripts/net-a2917.msh"
    PEER_ARGS=(-ppp)
fi
# A2-946: the caller may swap in another guest script and/or scorecard and
# tag the run dir; A2917_DIRTAG keeps the default run-slip/run-ppp names.
GUEST="${A2917_GUEST:-$GUEST}"
CHECK="${A2917_CHECK:-$CHECK}"
DIR="$WORK/run-${A2917_DIRTAG:-$MODE}"
# A2-946: the SSC Interrupts jumper is the card's own switch, not the
# runner's.  scripts/play-maux.sh boots every session with it Off, so the
# default here is now Off too; A2_SSC_IRQ=on opts back in (A2-917/A2-943 ran
# with it hard-on, which is exactly what A2-946 is testing).
SSC_IRQ_ENV=()
[[ ${A2_SSC_IRQ:-} == on ]] && SSC_IRQ_ENV=(-e A2_SSC_IRQ=on)
DBG_SSC="${A2_DEBUG_SSC:-2}"
# A2-946: the launcher's RTS flow control (the direct kernel raises RTS via
# the 6551 COMMAND register); let the caller turn it off to isolate it.
SSC_FLOW="${A2_SSC_FLOW:-2:rts}"
# A2-946: a diagnostic guest script is deliberately short, but the snapshot
# loop costs ~2x emulated time; let the caller raise the wall stop.
WALL_CAP="${A2917_WALL_CAP:-540}"

PEER_PID=""; EMU_PID=""
cleanup() {
    [[ -n $PEER_PID ]] && kill "$PEER_PID" 2>/dev/null || true
    emu_container_cleanup
}
trap cleanup EXIT INT TERM
say() { printf '%s\n' "$@"; }

if ((CHECKONLY)); then
    python3 "$CHECK" "$DIR" "$WORK" "$MODE" | tee "$DIR/scorecard.txt"
    exit "${PIPESTATUS[0]}"
fi

# ---------------------------------------------------------------- 1. inputs
say "== 1. tools, ROMs, card =="
mkdir -p "$WORK"
for t in a2slipd a2screen a2minix; do
    go build -o "$ROOT/build/tools/$t" "./cmd/$t"
done
ROMSRC=""
for c in "$ROOT/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
    [[ -d $c/apple2ee ]] && { ROMSRC=$c; break; }
done
[[ -n $ROMSRC ]] || { echo "test-net-a2917-mame: no MAME ROMs found" >&2; exit 1; }
rm -rf "$ROOT/build/roms"
mkdir -p "$ROOT/build/roms"
cp -a "$ROMSRC" "$ROOT/build/roms/mame"
[[ -f $FONT ]] || { echo "test-net-a2917-mame: no video ROM at $FONT" >&2; exit 1; }
mkdir -p "$ROOT/build/sliproms/a2ssc"
python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$ROOT"'/build/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
export MAME_ROMPATH="build/roms/mame;build/sliproms"
say "  card: $(sha256sum "$CARD" | cut -d' ' -f1) $(stat -c %s "$CARD") B"

# ---------------------------------------------------------------- 2. stage
cp "$CARD" "$WORK/card.hdv"
"$A2MINIX" put "$WORK/card.hdv" "$GUEST" "/root/$(basename "$GUEST")" --mode 0755 >/dev/null
"$A2MINIX" cat "$WORK/card.hdv" "/root/$(basename "$GUEST")" >"$WORK/staged.msh"
cmp -s "$WORK/staged.msh" "$GUEST" ||
    { echo "test-net-a2917-mame: staged /root/$(basename "$GUEST") differs from $GUEST" >&2; exit 1; }
sz=$(stat -c %s "$GUEST")
(( sz < 4096 )) || { echo "test-net-a2917-mame: $GUEST is $sz B (msh slurp limit)" >&2; exit 1; }
say "  staged /root/$(basename "$GUEST") ($sz B) and read back with a2minix cat"
say "  staged card: $(sha256sum "$WORK/card.hdv" | cut -d' ' -f1)"

PORT=$(( 20000 + RANDOM % 20000 ))
GUEST_NAME=$(basename "$GUEST")
KEYS="msh /root/$GUEST_NAME"$'\r'
MAMECMD=(scripts/emu-run.sh -n '<cname>' -i "$WORK/card.hdv" -o "$DIR" -p live
         -N host -P "$PORT" -d apple2ee -t 600 -T 1
         -e A2_CAPS=off -e A2_KEY_DELAY=6000 -e A2_LIVE=1 -e "A2_KEYS=$KEYS"
         "${SSC_IRQ_ENV[@]}" -e A2_SSC_FOLLOW_BAUD=2 -e "A2_SSC_FLOW=$SSC_FLOW" -e "A2_DEBUG_SSC=$DBG_SSC")
if ((STAGE)); then
    say "== 2. MAME command (not run: --stage-only) =="
    say "  MAME_ROMPATH=$MAME_ROMPATH ${MAMECMD[*]}"
    say "  peer: $A2SLIPD ${PEER_ARGS[*]} -listen 127.0.0.1:$PORT -pcap $WORK/$MODE.pcap"
    say "test-net-a2917-mame: --stage-only PASS (0 MAME invocations, 0 Docker launches)"
    exit 0
fi

# ---------------------------------------------------------------- 3. run
say "== 3. a2slipd -ppp + one MAME boot =="
rm -rf "$DIR"
"$A2SLIPD" "${PEER_ARGS[@]}" -listen "127.0.0.1:$PORT" -pcap "$WORK/$MODE.pcap" >"$WORK/slipd.log" 2>&1 &
PEER_PID=$!
sleep 0.5
kill -0 "$PEER_PID" 2>/dev/null || { echo "test-net-a2917-mame: a2slipd -ppp exited" >&2; exit 1; }
say "  a2slipd ${PEER_ARGS[*]} pid $PEER_PID on 127.0.0.1:$PORT (10.77.0.1 <-> 10.77.0.2)"

emu_container_new cname
MAMECMD[2]=$cname   # MAMECMD = (emu-run.sh -n <cname> ...)
printf '%s' "MAME_ROMPATH=$MAME_ROMPATH " >"$WORK/cmd.txt"
printf '%q ' "${MAMECMD[@]}" >>"$WORK/cmd.txt"; printf '\n' >>"$WORK/cmd.txt"
"${MAMECMD[@]}" >"$WORK/emu-$MODE.log" 2>&1 &
EMU_PID=$!
# emu-run.sh wipes and re-creates $DIR at startup, so every path below is
# (re)made inside the loop -- a mkdir before the background job races it.
frame=0; start=$(date +%s); seen=0; why=""
while kill -0 "$EMU_PID" 2>/dev/null; do
    if (( $(date +%s) - start > WALL_CAP )); then why="wall cap"; break; fi
    mkdir -p "$DIR/ctl" "$DIR/snaps" 2>/dev/null || true
    : >>"$DIR/transcript.txt" 2>/dev/null || true
    : >>"$DIR/markers.log" 2>/dev/null || true
    : >>"$DIR/timing.log" 2>/dev/null || true
    touch "$DIR/ctl/snap" 2>/dev/null || continue
    i=0
    while [[ ! -f $DIR/ctl/snap.done && $i -lt 300 ]]; do sleep 0.05; i=$((i + 1)); done
    [[ -f $DIR/ctl/snap.done ]] || continue
    rm -f "$DIR/ctl/snap.done"
    png=""
    for png in $(ls -t "$DIR"/*.png 2>/dev/null || true); do
        frame=$((frame + 1))
        base="$DIR/snaps/$(printf '%05d' "$frame")"
        mv "$png" "$base.png"
        "$A2SCREEN" -font "$FONT" "$base.png" >"$base.txt" 2>/dev/null || true
        cat "$base.txt" >>"$DIR/transcript.txt"
        printf '%05d %s\n' "$frame" "$(date +%s.%N)" >>"$DIR/timing.log"
        if grep -qE "$SENTINEL" "$base.txt"; then
            printf 'halted frame=%d\n' "$frame" >>"$DIR/markers.log"
            seen=1; why="halt seen"; break
        fi
    done
    ((seen)) && break
done
[[ -n $why ]] || why="MAME exited"
rm -f "$DIR/ctl/snap.done"
touch "$DIR/ctl/exit" 2>/dev/null || true
wait "$EMU_PID" 2>/dev/null || true
EMU_PID=""
kill -TERM "$PEER_PID" 2>/dev/null || true
wait "$PEER_PID" 2>/dev/null || true
PEER_PID=""
say "  captures: $(ls "$DIR/snaps"/*.txt 2>/dev/null | wc -l), stop: $why"
# A2-946: emu-run.sh already sends MAME's own stdout to $DIR/mame.log (the SSC
# taps -- CMD/OVRN/RD -- land there).  $WORK/emu-$MODE.log only carries
# emu-run.sh's own stderr, so fill mame.log from it solely if it is empty.
[[ -s $DIR/mame.log ]] || cp "$WORK/emu-$MODE.log" "$DIR/mame.log" 2>/dev/null || true

# ---------------------------------------------------------------- 4. score
say "== 4. scorecard =="
python3 "$CHECK" "$DIR" "$WORK" "$MODE" | tee "$DIR/scorecard.txt"
rc=${PIPESTATUS[0]}
say "== MAME runs: 1 of 3 =="
say "== containers left from this run: $(emu_container_left) =="
say "== evidence: $WORK =="
exit "$rc"
