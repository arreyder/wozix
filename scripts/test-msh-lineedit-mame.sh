#!/usr/bin/env bash
# test-msh-lineedit-mame.sh -- A2-923: msh's line editor, history, the
# VT100/xterm Home/End/Delete encodings and the LC div/mod, typed at the live
# console of a Direct Minix workstation card (a2-915 @ e27b76f) in real
# headless MAME.  One boot.
#
#   scripts/test-msh-lineedit-mame.sh --stage-only
#       HOST-only preflight: pin the card, copy it to $OUT (never mutate the
#       worktree card), prove the card's /bin/msh is byte-identical to the
#       branch build, count /bin, stage the ROMs, build a2screen, print the
#       MAME command.  0 MAME boots.
#
#   scripts/test-msh-lineedit-mame.sh
#       The run: boot, type the whole suite at msh$, capture the screen,
#       check the captures (check-a2923-captures.py), then fsck the post-run
#       card, compare block 0 and count leftover lab containers.
#
#   scripts/test-msh-lineedit-mame.sh --check-only
#       Re-run the checks against the retained run.  0 MAME boots, so a
#       check fix never costs one.
#
# The suite (each step's output is a unique marker, so a hung or failed step
# never reaches the next):
#   C1  history: two echoes, the //e Up arrow recalls the last, Left/Right
#       move, X and Y are inserted mid-line          -> CDX92Y3
#   C2  the raw $0B (OPTION+K) recalls, the IIe DELETE key ($7F) and
#       OPTION+H ($08) delete before the cursor       -> CDX2Y
#   C3  ^A start-of-line and ^E end-of-line           -> CT923Y
#   C4  ^U (OPTION+U, the documented way) kills it    -> AFTERU
#   C5  Home ESC[H / End ESC[F                        -> HM923Z
#   C6  Home ESC[1~ / End ESC[4~                      -> SS923W
#   C7  Home ESCOH / End ESCOF                        -> SSO923W
#   C8  forward Delete ESC[3~                         -> DL923
#   C9  unknown CSI/SS3 swallowed                     -> SW923
#   C10 LC udm/sdm arithmetic and $?                  -> 3 1 -3 -1 / 123 45 /
#                                                        32767 -32768 15 / RC=0
#   C11 ps / free / df / lsx | wc -l (the shell's own number formatting)
#   C12 sync, shutdown
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG="$ROOT/build/workstation-test/ws.hdv"
PIN=cf941f2d31bccbe2ab06f3dbef3e949e50b1b113aecd053e1cf96a21ba07e2d9
MSH_SHA=28cd37580a87894f89072b05c370d3f6d3a9b96dd441517ba329974ba0297045
MSH_SIZE=46443
OUT="$ROOT/build/a2923-mame"
STAGE=0
CHECK_ONLY=0
while [ $# -gt 0 ]; do
    case "$1" in
        --stage-only) STAGE=1; shift ;;
        --check-only) CHECK_ONLY=1; shift ;;
        --out) OUT=$2; shift 2 ;;
        --image) IMG=$2; shift 2 ;;
        *) echo "usage: $0 [--stage-only] [--check-only] [--out DIR] [--image PATH]" >&2; exit 2 ;;
    esac
done
case "$OUT" in "$ROOT"/*) ;; *) echo "test-msh-lineedit-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$ROOT/build/tools/a2screen"
A2SCREEN_FONT="$ROOT/build/roms/mame/apple2ee/342-0265-a.chr"
A2M="$ROOT/build/tools/a2minix"
CARD="$OUT/card-a2923-prestage.hdv"
FAILED=0
MAME_RUNS=0
trap 'emu_container_cleanup' EXIT
say() { echo "$@"; }

# The //e's own keys, in the harness.lua {k:...} language.  $0B/$08/$15 are
# OPTION+K/H/U: Control+those letters IS the arrow wire ($88/$95/$8B) and the
# kernel folds it to a CSI, while Solid Apple takes the non-CSI path and the
# reader gets the control code (docs/CONSOLE.md sec 4b: "a real ^U is typed
# OPTION+U").  ^A/^E have no arrow wire, so Control is enough.
build_keys() {
    local k=""
    # the card boots to root's msh$ at ~95 s emulated; two Returns are
    # harmless if they land earlier (the raw ring holds them for msh)
    k+=$'\r{w:400}\r{w:400}'
    # C1 history, the //e Up arrow, Left/Right, mid-line insert
    k+=$'echo \'AB923\'\r{w:900}'
    k+=$'echo \'CD923\'\r{w:900}'
    k+=$'{k:up}{k:left}{k:left}{k:left}{k:left}X{k:right}{k:right}Y{w:700}\r{w:1000}'
    # C2 raw $0B (OPTION+K) up; DELETE ($7F) and OPTION+H ($08) delete
    k+=$'{k:opt-k}{k:left}{k:delete}{k:left}{k:left}{k:opt-h}{w:700}\r{w:1000}'
    # C3 ^A and ^E
    k+=$'ho \'CT923\'{k:ctrl-a}ec{k:ctrl-e}Y{w:700}\r{w:1000}'
    # C4 ^U kills the line (OPTION+U)
    k+=$'echo \'KILL923\'{k:opt-u}{w:700}echo \'AFTERU\'\r{w:1000}'
    # C5 Home/End as ESC [ H / ESC [ F
    k+=$'ho \'HM923\'\x1b[Hec\x1b[FZ{w:700}\r{w:1000}'
    # C6 Home/End as ESC [ 1 ~ / ESC [ 4 ~
    k+=$'ho \'SS923\'\x1b[1~ec\x1b[4~W{w:700}\r{w:1000}'
    # C7 Home/End as ESC O H / ESC O F
    k+=$'ho \'SSO923\'\x1bOHec\x1bOFW{w:700}\r{w:1000}'
    # C8 forward Delete ESC [ 3 ~
    k+=$'echo \'DLQ923\'{k:left}{k:left}{k:left}{k:left}{k:left}\x1b[3~{w:700}\r{w:1000}'
    # C9 unknown CSI/SS3 swallowed whole
    k+=$'echo \'SW923\'\x1b[2~\x1b[5~\x1bOP\x1b[15~{w:700}\r{w:1000}'
    # C10 LC udm/sdm arithmetic, every sign combination
    k+=$'echo $((7 / 2)) $((7 % 2)) $((-7 / 2)) $((-7 % 2))\r{w:900}'
    k+=$'echo $((12345 / 100)) $((12345 % 100))\r{w:900}'
    k+=$'echo $((32767 / 1)) $((-32768 / 1)) $((255 % 16))\r{w:900}'
    k+=$'echo RC=$?\r{w:900}'
    # C11 the shell's own number formatting and a line count
    k+=$'ps\r{w:1500}'
    k+=$'free\r{w:1500}'
    k+=$'df\r{w:1500}'
    k+=$'lsx /bin | wc -l\r{w:2000}'
    # C12 clean halt
    k+=$'sync\r{w:1500}shutdown\r{w:2500}'
    printf '%s' "$k"
}

# marker -> what it proves; anchored: a capture is a window and the typed
# echo of a marker must not answer for its output
MARK_NAMES=(boot prompt cdx92y3 cdx2y ct923y afteru hm923z ss923w sso923w dl923 sw923
            a1 a2 a3 rc0 ps free df count halt)
MARK_RES=('^\[ OK \] Starting /bin/msh$' '^(a2e0|msh)[$]$' '^CDX92Y3$' '^CDX2Y$' '^CT923Y$'
          '^AFTERU$' '^HM923Z$' '^SS923W$' '^SSO923W$' '^DL923$' '^SW923$'
          '^3 1 -3 -1$' '^123 45$' '^32767 -32768 15$' '^RC=0$'
          '^ PID S BANK PPID  NI COMMAND$' '^ProcBanks: .*$'
          '^Filesystem 1K-blocks Used Available Use% Mounted-on$' '^[0-9]+$'
          '^System halted -- it is safe to reset\.$')
LAST_MARK=$(( ${#MARK_NAMES[@]} - 1 ))

stage() {
    say "== stage: card pin, msh identity, /bin count, ROMs, a2screen =="
    local sha; sha=$(sha256sum "$IMG" | cut -d' ' -f1)
    say "  card: $(stat -c %s "$IMG") B sha256 $sha"
    [ "$sha" = "$PIN" ] || { echo "  card pin FAIL (expected $PIN)"; exit 1; }
    say "  card pin PASS"
    cp "$IMG" "$CARD"
    dd if="$CARD" of="$OUT/block0.pre" bs=512 count=1 status=none
    [ -x "$A2M" ] || { echo "test-msh-lineedit-mame: $A2M missing" >&2; exit 1; }
    "$A2M" cat "$CARD" /bin/msh >"$OUT/msh-card.bin" 2>"$OUT/msh-cat.err" || {
        echo "  /bin/msh export FAIL: $(cat "$OUT/msh-cat.err")"; exit 1; }
    local msha msz; msha=$(sha256sum "$OUT/msh-card.bin" | cut -d' ' -f1)
    msz=$(stat -c %s "$OUT/msh-card.bin")
    say "  /bin/msh: $msz B sha256 $msha"
    [ "$msz" = "$MSH_SIZE" ] || { echo "  msh size FAIL (expected $MSH_SIZE)"; exit 1; }
    [ "$msha" = "$MSH_SHA" ] || { echo "  msh sha FAIL (expected $MSH_SHA)"; exit 1; }
    say "  msh identity PASS (byte-identical to build/bin/maux-llvm/msh.bin)"
    local n; n=$("$A2M" ls "$CARD" /bin | wc -l)
    [ "$n" -gt 100 ] || { echo "  /bin count FAIL ($n)"; exit 1; }
    # regenerated every stage: a stale file must not answer for a run (A2-920)
    python3 - "$n" "$MSH_SHA" "$PIN" >"$OUT/expected.json" <<'PY'
import json, sys
print(json.dumps({"bin_count": int(sys.argv[1]), "msh_sha256": sys.argv[2], "card_sha256": sys.argv[3]}))
PY
    say "  /bin entries: $n (expected.json written)"
    local src=""
    for c in "$ROOT/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { src=$c; break; }
    done
    [ -n "$src" ] || { echo "test-msh-lineedit-mame: no MAME ROMs" >&2; exit 1; }
    if [ ! -d "$ROOT/build/roms/mame/apple2ee" ]; then
        rm -rf "$ROOT/build/roms"; mkdir -p "$ROOT/build/roms"
        cp -a "$src" "$ROOT/build/roms/mame"
    fi
    mkdir -p "$ROOT/build/sliproms/a2ssc"
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$ROOT"'/build/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    export MAME_ROMPATH="build/roms/mame;build/sliproms"
    [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM" >&2; exit 1; }
    go build -o "$A2SCREEN" ./cmd/a2screen
    say "  roms staged; a2screen built"
}

# The MAME command, printed always and executed only in full mode.
mame_cmd() {
    local dir="$1" port="$2"
    printf 'MAME_ROMPATH=%q scripts/emu-run.sh -n <scoped> -i %q -o %q -p live -N host -P %q -d apple2ee -t 1200 -T 1 \\\n' \
        "${MAME_ROMPATH:-build/roms/mame;build/sliproms}" "$CARD" "$dir" "$port"
    printf '  -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_LIVE=1 -e A2_KEY_MODE=fields -e A2_KEYS=<the A2-923 suite>\\n'
}

run() {
    local dir="$OUT/run" cname port peer emu i frame=0
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    port=$((20000 + RANDOM % 20000))
    mkdir -p "$dir"
    # The SSC socket peer: the live profile's bitbanger needs a listener, and
    # a few bytes on the line keep the 6551 RX path honest.  Its log lives
    # OUTSIDE the run dir: emu-run.sh wipes -o at startup (A2-921).
    python3 - "$port" "$OUT/serial.peer.log" >"$OUT/serial.peer.out" 2>&1 <<'PY' &
import socket, sys, time, threading
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", int(sys.argv[1]))); s.listen(1)
c, _ = s.accept(); f = open(sys.argv[2], "wb")
def sender():
    n = 0
    while True:
        try:
            c.sendall(bytes([0x41 + (n % 26)])); n += 1
        except Exception:
            return
        time.sleep(0.5)
threading.Thread(target=sender, daemon=True).start()
while True:
    d = c.recv(4096)
    if not d: break
    f.write(d); f.flush()
PY
    peer=$!
    local keys; keys=$(build_keys)
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" -o "$dir" -p live
               -N host -P "$port" -d apple2ee -t 1200 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_LIVE=1 -e A2_KEY_MODE=fields
               -e "A2_KEYS=$keys")
    say "== run: $CARD =="
    printf 'MAME_ROMPATH=%q' "${MAME_ROMPATH:-build/roms/mame;build/sliproms}" >"$OUT/run-cmd.txt"
    printf ' %q' "${cmd[@]}" >>"$OUT/run-cmd.txt"; printf '\n' >>"$OUT/run-cmd.txt"
    "${cmd[@]}" >"$OUT/emu.log" 2>&1 &
    emu=$!
    MAME_RUNS=$((MAME_RUNS + 1))
    i=0
    while [ ! -d "$dir/cfg" ] && kill -0 "$emu" 2>/dev/null; do
        sleep 0.1; i=$((i + 1)); [ "$i" -gt 600 ] && break
    done
    cp "$OUT/run-cmd.txt" "$dir/cmd.txt"
    mkdir -p "$dir/ctl" "$dir/snaps"
    : >"$dir/transcript.txt"; : >"$dir/timing.log"; : >"$dir/markers.log"
    local start pc_same=0 last_pc="" why="" seen=0 next=0 next_prev=0
    local -a mframe
    for i in "${!MARK_NAMES[@]}"; do mframe[$i]=0; done
    start=$(date +%s)
    while kill -0 "$emu" 2>/dev/null; do
        [ $(( $(date +%s) - start )) -gt 1800 ] && { why="wall cap"; break; }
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
            if [ -n "$pcv" ] && [ "$pc_same" -ge 400 ]; then why="PC static at 0x$pcv"; break; fi
        done
        [ "$seen" = 1 ] && break
    done
    rm -f "$dir/ctl/snap.done"
    touch "$dir/ctl/exit" 2>/dev/null || true
    wait "$emu" 2>/dev/null || true
    kill "$peer" 2>/dev/null || true
    wait "$peer" 2>/dev/null || true
    printf 'frames=%d markers=%d why=%s\n' "$frame" "$next" "${why:-time budget}" >"$dir/summary.txt"
    cp "$OUT/serial.peer.log" "$dir/serial.peer.log" 2>/dev/null || true
    say "  run: $frame captures, markers $next/${#MARK_NAMES[@]}, why=${why:-time budget}"
}

post() {
    local dir="$OUT/run"
    say "== post-run: fsck, block 0, containers =="
    if [ -f "$dir/disk.hdv" ]; then
        fsck.minix -f "$dir/disk.hdv" >"$OUT/fsck.minix.log" 2>&1 && say "  fsck.minix rc 0" || { say "  fsck.minix FAIL"; FAILED=1; }
        "$A2M" fsck "$dir/disk.hdv" >"$OUT/a2minix-fsck.log" 2>&1 && say "  a2minix fsck rc 0" || { say "  a2minix fsck FAIL"; FAILED=1; }
        dd if="$dir/disk.hdv" of="$OUT/block0.post" bs=512 count=1 status=none
        cmp -s "$OUT/block0.pre" "$OUT/block0.post" && say "  block 0 identical" || { say "  block 0 CHANGED"; FAILED=1; }
    else
        say "  no post-run card"; FAILED=1
    fi
    # only this run's containers (emu-container.sh): an image-wide count is other agents' boots too
    local left; left=$(emu_container_left)
    say "  lab containers: $left"
    [ "$left" = 0 ] || FAILED=1
}

check() {
    local dir="$OUT/run"
    say "== check: $dir =="
    python3 "$ROOT/scripts/check-a2923-captures.py" --out "$dir" --expected "$OUT/expected.json" \
        | tee "$OUT/check.log" || FAILED=1
}

stage
if ((STAGE)); then
    say "== MAME command (not executed: --stage-only) =="
    mame_cmd "$OUT/run" "<port>"
    say "test-msh-lineedit-mame: --stage-only PASS (0 MAME boots)"
    exit 0
fi
if ((CHECK_ONLY)); then
    check
    post
    [ "$FAILED" = 0 ] && { say "test-msh-lineedit-mame: --check-only PASS (0 MAME boots)"; exit 0; }
    say "test-msh-lineedit-mame: --check-only FAIL"; exit 1
fi
run
check
post
say "== MAME boots this invocation: $MAME_RUNS =="
if [ "$FAILED" = 0 ]; then
    say "test-msh-lineedit-mame: PASS"
else
    say "test-msh-lineedit-mame: FAIL"
fi
exit "$FAILED"
