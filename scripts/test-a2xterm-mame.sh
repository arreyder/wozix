#!/usr/bin/env bash
# A2-1519: consolidated a2xterm qualification kit (folded from the A2-1486,
# A2-1497 and A2-1512 per-task copies).
#   * console captures are SGR-stripped before literal/marker matches (the
#     A2-1486 class of bug);
#   * the scorer (check-a2921-captures.py) owns the A2-1488 AllocColor op-84
#     verdict, build-aware against the 65-block flat / 80-block MAUX_LC=1
#     card inventory line, and recognizes both builds instead of expecting 65;
#   * --container NAME pins the scoped container name (default:
#     emu_container_new's unique name, which is still recorded for cleanup);
#   * --getty-off derives the ENABLE_GETTY=NO card from --image via
#     scripts/make-gettyoff-card.sh, so the live arm needs no per-task card;
#   * --check-only re-scores a retained run at 0 MAME boots.
# test-a2xterm-mame.sh -- A2-921: one-boot headless MAME qualification of
# a2xterm over a2netgw (a2-914 @ ae36a4b, card build/workstation-test/ws.hdv).
#
# a2xterm is the A2-914 remote X11 terminal: it connects with the same
# os/maux/x11/x11_client.c the host build uses and, since A2-1047, starts with
# no keyboard/font query: it decodes keys with its builtin evdev map and uses
# 8x13 metrics, so it creates and maps a 640x312 window (80x24 cells of 8x13,
# 720x408 only under -q), forks /bin/msh on a pipe, and redraws only the rows
# that changed (A2-916). A2-1328 refreshed the mock for exactly that path.
# This harness gives it a real X11 server to talk to, on the host, reached the
# way the card reaches anything: through the slot-2 6551 and a2netgw.
#
#   stage (0 boots): pin the card, stage /root/a2xterm-a2921.msh with the
#   display number baked in, and read it back with a2minix cat.
#
#   run (1 boot): start the mock X11 server on 127.0.0.1:6000+XDISP and
#   a2netgw on 127.0.0.1:GWPORT with a one-rule policy that allows exactly
#   that destination; boot the card with A2_SSC_IRQ=on (the kernel's SYS_NET
#   receive is interrupt-driven and the SSC's Interrupts jumper is latched at
#   reset) and the SSC bridged to a2netgw through the `live` profile; type
#   `msh /root/a2xterm-a2921.msh`; the mock types `echo A2921-X11-OK` and
#   `exit` into the X11 session; then `sync` and `shutdown`.
#
#   check (0 boots): scripts/check-a2921-captures.py over the captures, the
#   mock's verdict and the gateway's log, plus fsck.minix -f, a2minix fsck,
#   block 0 against the pin, and the leftover-container count.
#
# usage: test-a2xterm-mame.sh [--stage-only] [--check-only] [--out DIR]
#          [--image PATH] [--pin SHA] [--container NAME] [--getty-off]
#          [--preflight-roms]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# HF-03 (A2-1387): derive MAME_ROMPATH from --out (repo-root-relative, as
# emu-run.sh forwards it into a container mounting $ROOT at /work) instead
# of hardcoding build/a2921-mame -- a custom --out previously staged ROMs
# where MAME never looked. preflight_roms fails fast with the missing path.
# --- getty/rompath preflight helpers (extracted by test-harness-failfast-host.sh) ---
derive_mame_rompath() {
    local rel; rel=$(realpath --relative-to="$ROOT" "$1")
    printf '%s/roms/mame;%s/roms/sliproms' "$rel" "$rel"
}
preflight_roms() {
    local out=$1 rompath=$2
    [ -d "$out/roms/mame/apple2ee" ] && [ -n "$(ls -A "$out/roms/mame/apple2ee" 2>/dev/null)" ] || {
        echo "test-a2xterm-mame: missing ROM dir: $out/roms/mame/apple2ee (MAME_ROMPATH=$rompath)" >&2; return 1; }
    [ -f "$out/roms/sliproms/a2ssc/341-0065-a.bin" ] || {
        echo "test-a2xterm-mame: missing ROM file: $out/roms/sliproms/a2ssc/341-0065-a.bin (MAME_ROMPATH=$rompath)" >&2; return 1; }
}
# getty_collision_verdict RC_TEXT GETTY_OFF -- prints the reason and returns
# 0 (safe) or 3 (collision).  The deterministic ws.hdv ships
# ENABLE_GETTY=AUTO; the guest then starts getty on the Slot-2 SSC -- the
# same wire SYS_NET needs -- and the session sees the Wozix login banner
# instead of the X11 setup (make-gettyoff-card.sh's header).  --getty-off
# stages ENABLE_GETTY=NO; the stage() caller auto-derives it when the card
# is AUTO/YES and the flag was not passed (A2-1528).
getty_collision_verdict() {
    local rc_text=$1 getty_off=$2
    printf '%s\n' "$rc_text" | grep -qxE 'ENABLE_GETTY=(AUTO|YES)' || return 0
    [ "$getty_off" = 1 ] && return 0
    echo "the card sets ENABLE_GETTY=AUTO/YES: getty owns SSC2 and collides with Slot-2 SYS_NET (the Wozix login banner appears on the SYS_NET wire); use --getty-off (auto-derived here)"
    return 3
}
# --- end getty/rompath preflight helpers ---
# --preflight-roms: HOST-only early exit (before toolchain/stage work):
# print the derived rompath and fail fast if the ROMs are not under --out.
# Scan a copy of "$@" so the main parse below still sees the real args.
_a2_preflight=0; _a2_out="$ROOT/build/a2921-mame"; _a2_scan=("$@")
while [ ${#_a2_scan[@]} -gt 0 ]; do
    case "${_a2_scan[0]}" in
        --preflight-roms) _a2_preflight=1; _a2_scan=("${_a2_scan[@]:1}") ;;
        --out) _a2_out=${_a2_scan[1]:-}; _a2_scan=("${_a2_scan[@]:2}") ;;
        *) _a2_scan=("${_a2_scan[@]:1}") ;;
    esac
done
if [ "$_a2_preflight" = 1 ]; then
    case "$_a2_out" in "$ROOT"/*) ;; *) echo "test-a2xterm-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
    _a2_rompath=$(derive_mame_rompath "$_a2_out")
    echo "MAME_ROMPATH=$_a2_rompath"
    preflight_roms "$_a2_out" "$_a2_rompath" || exit 1
    echo "test-a2xterm-mame: ROM preflight PASS ($_a2_out)"
    exit 0
fi
unset _a2_preflight _a2_out _a2_scan
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG="$ROOT/build/workstation-test/ws.hdv"
PIN=233951ee0e821ebbe3f6115edc7a56b79bf6a6f075717e405b6a1bf21fe2e83b
OUT="$ROOT/build/a2921-mame"
MOCK="$ROOT/scripts/a2xterm-mock-x11.py"
CHECK="$ROOT/scripts/check-a2921-captures.py"
TEE="$ROOT/scripts/a2xterm-serial-tee.py"
GUEST="$ROOT/scripts/a2xterm-a2921.msh"
GUEST_NAME=a2xterm-a2921.msh
STAGE=0
CHECK_ONLY=0
CONTAINER=""
GETTY_OFF=0
while [ $# -gt 0 ]; do
    case "$1" in
        --stage-only) STAGE=1; shift ;;
        --check-only) CHECK_ONLY=1; shift ;;
        --out) OUT=$2; shift 2 ;;
        --image) IMG=$2; shift 2 ;;
        --pin) PIN=$2; shift 2 ;;
        --container) CONTAINER=$2; shift 2 ;;
        --getty-off) GETTY_OFF=1; shift ;;
        --preflight-roms) shift ;;  # handled by the early scan above
        *) echo "usage: $0 [--stage-only] [--check-only] [--out DIR] [--image PATH] [--pin SHA] [--container NAME] [--getty-off] [--preflight-roms]" >&2; exit 2 ;;
    esac
done
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a2xterm-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2MINIX="$OUT/tools/a2minix"
A2NETGW="$OUT/tools/a2netgw"
PRESTAGE="$OUT/card-a2914-prestage.hdv"   # pristine copy of the built card
CARD="$OUT/card-a2921-staged.hdv"         # the copy the run actually uses
STAGED="$OUT/$GUEST_NAME"                 # the guest script with the display baked in
RUN="$OUT/run"
FAILED=0
MAME_RUNS=0
MOCK_PID=""; GW_PID=""; TEE_PID=""
cleanup() {
    [ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null || true
    [ -n "$GW_PID" ] && kill "$GW_PID" 2>/dev/null || true
    [ -n "$TEE_PID" ] && kill "$TEE_PID" 2>/dev/null || true
    emu_container_cleanup
}
trap cleanup EXIT INT TERM
say() { printf '%s\n' "$@"; }
# A2-1519: strip ANSI SGR from a capture before literal/marker matching; the
# guest can print colored output (lsx/rgrep --color) and an escape sequence
# must never split a token (the A2-1486 grep bug).  0x9b is a CSI byte.
strip_sgr() { sed -e $'s/\x1b\\[[0-9;]*m//g' -e $'s/\x9b[0-9;]*m//g'; }

# marker -> what it proves.  Whole output lines (never the echo of a typed
# command), leading blanks allowed: lab-format output is LF-only and can
# leave the console in a staircase.
MARK_NAMES=(boot-prompt start help-rc xterm done halted)
MARK_RES=('^msh\$ '
          '^[[:space:]]*A2921-START[[:space:]]*$'
          '^[[:space:]]*A2921-HELP-RC=2[[:space:]]*$'
          '^[[:space:]]*A2921-XTERM[[:space:]]*$'
          '^[[:space:]]*A2921-DONE[[:space:]]*$'
          '^[[:space:]]*System halted -- it is safe to reset\.[[:space:]]*$')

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
    [ -n "$src" ] || { echo "test-a2xterm-mame: no MAME ROMs" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools" \
        "$ROOT/build/tmp" "$ROOT/build/gocache"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    # the SSC card ROM is a synthetic stub on every card here (A2-679)
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    # repo-root-relative: emu-run.sh forwards -rompath into a container that
    # only mounts $ROOT at /work, so a host-absolute path is NOT FOUND.
    # HF-03: derived from --out, and verified present before any Docker boot.
    export MAME_ROMPATH="$(derive_mame_rompath "$OUT")"
    preflight_roms "$OUT" "$MAME_ROMPATH" || exit 1
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2MINIX" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2MINIX" ./cmd/a2minix
    [ -x "$A2NETGW" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2NETGW" ./cmd/a2netgw
    say "  roms staged at $OUT/roms; a2screen + a2minix + a2netgw ready"

    # the pristine copy is the pin of record; the run uses a second copy that
    # only ever differs from it by the staged /root script
    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    # A2-1528: a card with ENABLE_GETTY=AUTO/YES starts getty on SSC2, the
    # SYS_NET wire; the run would time out on the login banner.  Detect it
    # before the boot and auto-derive the ENABLE_GETTY=NO variant (the same
    # recipe --getty-off stages), so the default run cannot hit the wall.
    rc_text=$("$A2MINIX" cat "$PRESTAGE" /etc/rc.conf)
    getty_rc=0
    getty_reason=$(getty_collision_verdict "$rc_text" "$GETTY_OFF") || getty_rc=$?
    if [ "$getty_rc" = 3 ]; then
        say "  getty: $getty_reason"
        say "  getty: auto-deriving the ENABLE_GETTY=NO card (equivalent to --getty-off)"
        GETTY_OFF=1
    elif [ "$getty_rc" != 0 ]; then
        echo "test-a2xterm-mame: getty preflight failed: $getty_reason" >&2
        exit 1
    fi
    # A2-1519: --getty-off derives the ENABLE_GETTY=NO card here (the recipe
    # A2-1473/A2-1428/A2-1486/A2-1512 each carried a per-task copy of).  Only
    # /etc/rc.conf differs; block 0 stays the pin of record for the cmp below.
    if [ "$GETTY_OFF" = 1 ]; then
        GETTYOFF="$OUT/card-gettyoff.hdv"
        A2MINIX="$A2MINIX" scripts/make-gettyoff-card.sh "$PRESTAGE" "$GETTYOFF" >"$OUT/gettyoff.log" 2>&1 || {
            tail -5 "$OUT/gettyoff.log"; exit 1; }
        say "  getty-off  $(sha256sum "$GETTYOFF" | cut -d' ' -f1) (only /etc/rc.conf ENABLE_GETTY changed)"
        cp "$GETTYOFF" "$CARD.tmp"
    else
        cp "$PRESTAGE" "$CARD.tmp"
    fi
    mv "$CARD.tmp" "$CARD"
    # @XDISP@ -> the display the mock will listen on in this run
    XDISP=$(( 60 + RANDOM % 30 ))
    sed -e "s/@XDISP@/$XDISP/g" "$GUEST" > "$STAGED"
    say "  guest script: $GUEST_NAME with display 127.0.0.1:$XDISP ($(stat -c %s "$STAGED") B)"
    "$A2MINIX" put "$CARD" "$STAGED" "/root/$GUEST_NAME" --mode 0755 >/dev/null
    # verify the staged copy before spending a boot: the path a2minix put
    # writes to is the TARGET path, not the source basename
    "$A2MINIX" cat "$CARD" "/root/$GUEST_NAME" > "$OUT/staged-check.msh" || { echo "  staged script not readable"; exit 1; }
    if cmp -s "$OUT/staged-check.msh" "$STAGED"; then
        say "  staged /root/$GUEST_NAME is byte-identical to $STAGED"
    else
        echo "  staged script differs from the source"; exit 1
    fi
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"
    "$A2MINIX" stat "$PRESTAGE" /bin/a2xterm | sed -n 's/^/  card \/bin\/a2xterm:/p'
}

# A2_KEY_DELAY (5000 frames ~ 83 s) is before the `msh$' prompt on this card,
# so the leading Returns only clear the keyboard buffer and the command is
# read the moment msh is live.  The sync/shutdown keys typed while the script
# runs stay in the console buffer and are read when it returns, so the waits
# below only have to be typical, not exact.
build_keys() {
    local k=""
    k+=$'\r{w:300}\r{w:300}'
    k+=$'msh /root/'"$GUEST_NAME"$'\r{w:30000}' 
    k+=$'sync\r{w:1500}'
    k+=$'shutdown\r{w:1500}'
    printf '%s' "$k"
}

run() {
    local dir="$RUN" cname i frame=0 gwport teepx mockpx
    rm -rf "$dir" 2>/dev/null || true
    if [ -n "$CONTAINER" ]; then
        cname=$CONTAINER; EMU_CONTAINERS="$EMU_CONTAINERS $cname"
    else
        emu_container_new cname
    fi
    mkdir -p "$dir"
    mockpx=$((6000 + XDISP))
    gwport=$((20000 + RANDOM % 20000))
    teepx=$((gwport + 1))
    # emu-run.sh wipes -o at startup, so every log the host side writes lives
    # in $OUT and is copied into $dir when the run is over
    rm -f "$OUT/mock-x11.json" "$OUT/mock-x11.log" "$OUT/netgw.log" "$OUT/tee.log"
    say "== run: 1 MAME boot; mock X11 127.0.0.1:$mockpx; tee 127.0.0.1:$teepx -> a2netgw 127.0.0.1:$gwport =="
    python3 "$MOCK" --listen "127.0.0.1:$mockpx" --log "$OUT/mock-x11.json" \
        --type0 'echo A2921-X11-OK' --type1 'exit' --expect A2921-X11-OK \
        --timeout 1500 >"$OUT/mock-x11.log" 2>&1 &
    MOCK_PID=$!
    # the mock's destination needs a CIDR rule, not a host rule: the
    # gateway's policy admits a *name* only while it resolves to a public
    # address, and loopback/private/link-local need an explicit prefix
    # (internal/netgw/policy.go: AllowAddr).  A host rule here is silently
    # refused, which is exactly how boot 2's `-allow 127.0.0.1:PORT` behaved:
    # HELLO answered, OPEN denied, guest "cannot connect".
    "$A2NETGW" -v -listen "127.0.0.1:$gwport" -allow "127.0.0.1/32:$mockpx" \
        >"$OUT/netgw.log" 2>&1 &
    GW_PID=$!
    # A2-1440: pre-boot listen probe -- do not launch MAME until the mock
    # is actually accepting (the mock loop-accepts, so a bare connect/close
    # probe is safe and does not consume the real client's accept).
    local probe_ok=0 probe_i
    for probe_i in $(seq 1 50); do
        kill -0 "$MOCK_PID" 2>/dev/null || break
        if python3 -c 'import socket,sys; s=socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=1); s.close()' "$mockpx" 2>/dev/null; then
            probe_ok=1; break
        fi
        sleep 0.1
    done
    [ "$probe_ok" = 1 ] || { echo "test-a2xterm-mame: mock X11 not listening on 127.0.0.1:$mockpx (see $OUT/mock-x11.log)" >&2; exit 1; }
    say "  mock X11 listen probe PASS (127.0.0.1:$mockpx)"
    kill -0 "$MOCK_PID" 2>/dev/null || { echo "test-a2xterm-mame: mock X11 exited" >&2; exit 1; }
    kill -0 "$GW_PID" 2>/dev/null || { echo "test-a2xterm-mame: a2netgw exited" >&2; exit 1; }
    python3 "$TEE" --listen "$teepx" --to "127.0.0.1:$gwport" --log "$OUT/tee.log" --open-timeout 90 \
        >"$OUT/tee.out" 2>&1 &
    TEE_PID=$!
    sleep 0.5
    kill -0 "$TEE_PID" 2>/dev/null || { echo "test-a2xterm-mame: serial tee exited" >&2; exit 1; }
    local keys; keys=$(build_keys)
    # HF-01: emu-run re-hashes the staged CARD at boot (PIN pins the pristine
    # image in stage(); CARD differs by the staged guest script).
    local card_sha; card_sha=$(sha256sum "$CARD" | cut -d' ' -f1)
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" --expect-sha256 "$card_sha" -o "$dir" -p live
               -N host -P "$teepx" -d apple2ee -t 1800 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=5000 -e A2_LIVE=1 -e A2_SSC_IRQ=on
               -e A2_SSC_FOLLOW_BAUD=2 -e A2_SSC_FLOW=2:rts
               -e "A2_KEYS=$keys")
    printf 'MAME_ROMPATH=%q %q' "$MAME_ROMPATH" "${cmd[0]}" >"$dir/cmd.txt"
    printf ' %q' "${cmd[@]:1}" >>"$dir/cmd.txt"; printf '\n' >>"$dir/cmd.txt"
    printf '# mock : python3 %s --listen 127.0.0.1:%s --log %s/mock-x11.json\n' "$MOCK" "$mockpx" "$OUT" >>"$dir/cmd.txt"
    printf '# tee  : python3 %s --listen %s --to 127.0.0.1:%s --log %s/tee.log\n' "$TEE" "$teepx" "$gwport" "$OUT" >>"$dir/cmd.txt"
    printf '# netgw: %s -v -listen 127.0.0.1:%s -allow 127.0.0.1/32:%s\n' "$A2NETGW" "$gwport" "$mockpx" >>"$dir/cmd.txt"
    "${cmd[@]}" >"$dir/emu.log" 2>&1 &
    local emu=$!
    MAME_RUNS=$((MAME_RUNS + 1))
    i=0
    while [ ! -d "$dir/cfg" ] && kill -0 "$emu" 2>/dev/null; do
        sleep 0.1; i=$((i + 1)); [ "$i" -gt 900 ] && break
    done
    mkdir -p "$dir/ctl" "$dir/snaps"
    : >"$dir/transcript.txt"; : >"$dir/timing.log"; : >"$dir/markers.log"
    local start pc_same=0 last_pc="" why="" seen=0 next=0 next_prev=0
    local -a mframe
    for i in "${!MARK_NAMES[@]}"; do mframe[$i]=0; done
    start=$(date +%s)
    while kill -0 "$emu" 2>/dev/null; do
        if [ $(( $(date +%s) - start )) -gt 2400 ]; then why="wall cap"; break; fi
        # A2-1528: a getty login banner on the SSC2 wire means the card still
        # has getty enabled and SYS_NET can never open; stop at the first
        # banner instead of waiting for the 2400 s wall cap.
        if [ -f "$OUT/tee.log" ] && grep -qE 'login:' "$OUT/tee.log"; then
            why="getty login on SSC2 (rerun with --getty-off)"
            break
        fi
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
            "$A2SCREEN" -font "$A2SCREEN_FONT" "$base.png" 2>/dev/null | strip_sgr >"$base.txt" || true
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
    for i in $(seq 1 150); do
        [ -f "$OUT/mock-x11.json" ] && break
        kill -0 "$MOCK_PID" 2>/dev/null || break
        sleep 0.2
    done
    kill "$MOCK_PID" 2>/dev/null || true; wait "$MOCK_PID" 2>/dev/null || true
    kill "$TEE_PID" 2>/dev/null || true; wait "$TEE_PID" 2>/dev/null || true
    kill "$GW_PID" 2>/dev/null || true; wait "$GW_PID" 2>/dev/null || true
    MOCK_PID=""; GW_PID=""; TEE_PID=""
    cp "$OUT/mock-x11.json" "$OUT/mock-x11.log" "$OUT/tee.log" "$OUT/netgw.log" "$dir/" 2>/dev/null || true
    printf 'frames=%d markers=%d why=%s\n' "$frame" "$next" "${why:-time budget}" >"$dir/summary.txt"
    say "  run: $frame captures, markers $next/${#MARK_NAMES[@]}, why=${why:-time budget}"
}

checks() {
    local dir="$RUN"
    say "== checks =="
    if [ ! -f "$dir/summary.txt" ]; then
        say "  FAIL no run under $dir"; FAILED=1; return
    fi
    if grep -q 'getty login on SSC2' "$dir/summary.txt" 2>/dev/null; then
        say "  FAIL getty login banner on SSC2: SYS_NET cannot open; rerun with --getty-off"
        FAILED=1; return
    fi
    # The scorer owns the A2-1488 X11 AllocColor op-84 verdict (build-aware
    # for the 65-block flat / 80-block MAUX_LC=1 card inventory line) and the
    # SGR-stripped literal checks; the shell adds fsck/block-0/containers.
    python3 "$CHECK" "$dir" "$dir/mock-x11.json" "$dir/netgw.log" "$dir/tee.log" || FAILED=1
    # host: the card is clean, block 0 intact, no container left behind
    local img="$dir/disk.hdv"
    if [ -f "$img" ]; then
        if fsck.minix -f "$img" >"$dir/fsck.minix.log" 2>&1; then say "  ok   fsck.minix -f after the run"; else say "  FAIL fsck.minix: $(tail -1 "$dir/fsck.minix.log")"; FAILED=1; fi
        if "$A2MINIX" fsck "$img" >"$dir/a2minix-fsck.log" 2>&1; then say "  ok   a2minix fsck (s_state clean)"; else say "  FAIL a2minix fsck: $(tail -1 "$dir/a2minix-fsck.log")"; FAILED=1; fi
        if cmp -n 1024 "$PRESTAGE" "$img" >"$dir/block0.cmp" 2>&1; then say "  ok   block 0 unchanged"; else say "  FAIL block 0 changed"; FAILED=1; fi
        say "  postrun   $(sha256sum "$img" | cut -d' ' -f1)"
    else
        say "  FAIL no post-run image"; FAILED=1
    fi
    say "== containers left: $(emu_container_left) =="
}

if [ "$CHECK_ONLY" = 1 ]; then
    say "== check-only: re-running the checks on $RUN (0 MAME boots) =="
    A2MINIX="$OUT/tools/a2minix"
    [ -x "$A2MINIX" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2MINIX" ./cmd/a2minix
    [ -f "$PRESTAGE" ] || { say "  FAIL no pristine copy at $PRESTAGE"; exit 1; }
    checks
    say "== MAME runs: 0 (--check-only) =="
    [ "$FAILED" = 0 ] && say "test-a2xterm-mame: PASS" || say "test-a2xterm-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-a2xterm-mame: --stage-only PASS"
    exit 0
fi
run
checks
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-a2xterm-mame: PASS" || say "test-a2xterm-mame: FAIL"
[ "$FAILED" = 0 ]
