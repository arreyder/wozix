#!/usr/bin/env bash
# test-a2947-mame.sh -- A2-947: one bounded a2prof capture of the promoted
# a2-934 workstation card (ab4f1606...), six named mark windows.
#
# The single boot runs scripts/a2947-all.msh on a *scratch copy* of the
# promoted card (which differs from it only by the staged /root script and the
# mkmark fixture; the promoted image's sha256 is recorded before and after):
#
#   windows 0-4  the workstation + Minix VFS hot paths -- lsx /, lsx /bin,
#                ten stats, cksum of a small and a medium file, msh -c
#   window 5     one whole a2xterm session, driven by the A2-921 mock X11
#                server through a2netgw over the slot-2 6551
#
# a2prof reads the MAME trace (A2_PROFILE, A2_PROFILE_MEM=io so the profiler
# can replay the soft switches and attribute cycles to main/LC vs the
# process's RamWorks bank).  The symbols are the kernel's Merlin32 listing
# (scripts/a2947-labels.py) plus each window's tool ELF.
#
# Analysis is host-only and re-runnable at 0 boots:
#   scripts/a2947-analyze.py --dir build/a2947-mame --run run1
# which slices the trace per mark window and runs a2prof on each slice, so a
# symbol-binding or window fix never costs a boot.
#
# usage: test-a2947-mame.sh [--stage-only] [--check-only] [--out DIR]
#          [--image PATH] [--pin SHA] [--tree PATH] [--variant a2947|a2953]
#          [--script NAME] [--windows N] [--wall SECS]
#
# A2-953 reuses this runner for a matched A/B against another tree's card:
#   --tree PATH      the tree whose build/ holds the kernel listing, the tool
#                    ELFs and the Bank-59 image (default: this worktree).  An
#                    A/B run MUST use the candidate's own symbols -- its
#                    Bank-59 image differs even when the kernel listing is
#                    byte-identical.
#   --variant NAME   the window table + marker names (a2947 = 6 windows,
#                    a2953 = 8: the six plus lsslot and w5100ctl).
#   --script NAME    the guest script under scripts/ (default a2947-all.msh).
#   --windows N      mark windows in that script -> A2_PROFILE_STOP=mark:2N.
#   --wall SECS      the runner's own cap (default 4800; the emulator's hard
#                    cap is emu-run.sh's -t, which this must stay under).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG="$ROOT/build/disks/maux-direct-workstation.hdv"
PIN=ab4f16062f5c4a66962c0efd2ec77d54d6dc9d90d9d157b7afaadd129279d23f
OUT="$ROOT/build/a2947-mame"
TREE="$ROOT"
VARIANT=a2947
SCRIPT=a2947-all.msh
WINDOWS=6
WALL=4800
STAGE=0
CHECK_ONLY=0
while [ $# -gt 0 ]; do
    case "$1" in
        --stage-only) STAGE=1; shift ;;
        --check-only) CHECK_ONLY=1; shift ;;
        --out) OUT=$2; shift 2 ;;
        --image) IMG=$2; shift 2 ;;
        --pin) PIN=$2; shift 2 ;;
        --tree) TREE=$2; shift 2 ;;
        --variant) VARIANT=$2; shift 2 ;;
        --script) SCRIPT=$2; shift 2 ;;
        --windows) WINDOWS=$2; shift 2 ;;
        --wall) WALL=$2; shift 2 ;;
        *) echo "usage: $0 [--stage-only] [--check-only] [--out DIR] [--image PATH] [--pin SHA] [--tree PATH] [--variant a2947|a2953] [--script NAME] [--windows N] [--wall SECS]" >&2; exit 2 ;;
    esac
done
case "$VARIANT" in
    a2947) SCRIPT_DONE=A2947-ALL-DONE ;;
    a2953) SCRIPT_DONE=A2953-ALL-DONE ;;
    *) echo "test-a2947-mame: unknown --variant $VARIANT" >&2; exit 2 ;;

esac
[ -d "$TREE" ] || { echo "test-a2947-mame: no --tree $TREE" >&2; exit 2; }
[ -f "$ROOT/scripts/$SCRIPT" ] || { echo "test-a2947-mame: no --script $SCRIPT" >&2; exit 2; }
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a2947-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT"
A2SCREEN="$OUT/tools/a2screen"
A2M="$OUT/tools/a2minix"
A2GW="$OUT/tools/a2netgw"
A2PROF="$ROOT/build/tools/a2prof"
A2SCREEN_FONT=""
PRESTAGE="$OUT/card-a2947-prestage.hdv"
CARD="$OUT/card-a2947-staged.hdv"
RUN="$OUT/run1"
FAILED=0
MAME_RUNS=0
MOCK_PID=""; GW_PID=""; TEE_PID=""

cleanup() {
    [ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null || true
    [ -n "$GW_PID" ] && kill "$GW_PID" 2>/dev/null || true
    [ -n "$TEE_PID" ] && kill "$TEE_PID" 2>/dev/null || true
    emu_container_cleanup
    sleep 0.3
}
trap cleanup EXIT INT TERM

say() { printf '%s\n' "$@"; }

# the trace path the harness writes: emu-run.sh mounts $ROOT at /work, so it
# must be repo-root-relative, like MAME_ROMPATH
rel() { printf '%s' "${1#$ROOT/}"; }

stage() {
    say "== stage: card pin, ROMs, tools, the mkmark fixture, the guest script =="
    [ -f "$IMG" ] || { echo "test-a2947-mame: no card at $IMG" >&2; exit 1; }
    local sha
    sha=$(sha256sum "$IMG" | cut -d' ' -f1)
    say "  card: $(stat -c %s "$IMG") B sha256 $sha"
    if [ -n "$PIN" ]; then
        [ "$sha" = "$PIN" ] || { echo "  card pin FAIL (expected $PIN)"; exit 1; }
        say "  card pin PASS"
    fi
    printf '%s\n' "$sha" > "$OUT/promoted-sha.txt"

    local src=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { src=$c; break; }
    done
    [ -n "$src" ] || { echo "test-a2947-mame: no MAME ROMs" >&2; exit 1; }
    mkdir -p "$OUT/roms" "$OUT/roms/sliproms/a2ssc" "$OUT/tools" "$ROOT/build/tmp" "$ROOT/build/gocache" "$ROOT/build/prof"
    rm -rf "$OUT/roms/mame"
    cp -a "$src" "$OUT/roms/mame"
    A2SCREEN_FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr 2>/dev/null | head -1 || true)
    [ -n "$A2SCREEN_FONT" ] && [ -f "$A2SCREEN_FONT" ] || { echo "no video ROM under $OUT/roms/mame/apple2ee" >&2; exit 1; }
    python3 -c 'b=bytearray(2048); b[0x705],b[0x707],b[0x70b],b[0x70c]=0x38,0x18,0x01,0x31; open("'"$OUT"'/roms/sliproms/a2ssc/341-0065-a.bin","wb").write(b)'
    export MAME_ROMPATH="$(rel "$OUT")/roms/mame;$(rel "$OUT")/roms/sliproms"
    [ -x "$A2SCREEN" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2SCREEN" ./cmd/a2screen
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    [ -x "$A2GW" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2GW" ./cmd/a2netgw
    [ -x "$A2PROF" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2PROF" ./cmd/a2prof
    say "  roms staged at $OUT/roms; a2screen + a2minix + a2netgw + a2prof ready"

    # the profiling fixture: a 1.6 KiB tool whose only job is to write the
    # mark byte.  The card's `poke` refuses main memory (mem_core.h), so no
    # shipped tool can drop a mark from an msh script.  Built here, staged on
    # the scratch copy only -- never on the promoted image.
    MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Oz -Wl,-Map="$ROOT/build/prof/mkmark.map" \
        -o "$ROOT/build/prof/mkmark.bin" tests/prof/mkmark.c
    say "  mkmark: $(stat -c %s "$ROOT/build/prof/mkmark.bin") B"

    # the kernel's symbols: the Merlin32 listing is the only symbol record the
    # direct kernel has, so convert it to the ld65 -Ln form a2prof reads.  The
    # listing comes from --tree: an A/B run must not read the baseline's
    # addresses, even though A2-953 found the two listings byte-identical.
    [ -f "$TREE/build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt" ] || \
        { echo "test-a2947-mame: no kernel listing under $TREE" >&2; exit 1; }
    python3 -I -B scripts/a2947-labels.py "$TREE/build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt" \
        "$OUT/kernel.lbl" | tail -1

    # the pristine copy is the pin of record; the run uses a second copy that
    # only ever differs from it by the staged /root script and mkmark
    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    # --gid 2048 is the ProDOS aux type / load address $0800 (A2-590): every
    # /bin tool carries it in the inode's gid field and the kernel refuses 0
    "$A2M" put "$CARD" "$ROOT/build/prof/mkmark.bin" /bin/mkmark --mode 0755 --uid 0 --gid 2048 >/dev/null
    say "  staged /bin/mkmark"
    "$A2M" stat "$CARD" /bin/mkmark | grep -q 'aux: \$0800' || { echo "  /bin/mkmark lost its load address"; exit 1; }

    # the guest script carries the mock X11 display number
    local xdisp
    xdisp=$(( 60 + RANDOM % 30 ))
    # The guest heap is small and msh slurps the whole script into it
    # (apps/maux/msh.c: slurp_fd reads it 128 B at a time into one string
    # buffer), so the staged copy drops the comment lines and is size-guarded.
    # A2-953 boot 1: a 3,461 B staged script made msh exit `msh: oom` at the
    # prompt before the first mark; the same script stripped to 603 B ran.
    grep -v '^[[:space:]]*#' "scripts/$SCRIPT" | sed -e "s/@XDISP@/$xdisp/g" > "$OUT/$SCRIPT.staged"
    grep -q "127.0.0.1:$xdisp" "$OUT/$SCRIPT.staged" || { echo "  xdisp substitution failed"; exit 1; }
    local sbytes
    sbytes=$(stat -c %s "$OUT/$SCRIPT.staged")
    say "  staged script: $sbytes B (comments stripped)"
    [ "$sbytes" -le 2048 ] || \
        { echo "  staged script is $sbytes B; msh slurps it into a small heap and exits 'msh: oom' (A2-953)" >&2; exit 1; }
    printf '%s\n' "$xdisp" > "$OUT/xdisp.txt"
    "$A2M" put "$CARD" "$OUT/$SCRIPT.staged" "/root/$SCRIPT" --mode 0755 >/dev/null
    "$A2M" cat "$CARD" "/root/$SCRIPT" | grep -q "$SCRIPT_DONE" || { echo "  staged script not readable"; exit 1; }
    say "  staged /root/$SCRIPT (mock X11 display 127.0.0.1:$xdisp)"
    say "  pristine  $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged    $(sha256sum "$CARD" | cut -d' ' -f1)"

    say "== stage: host self-tests (0 MAME boots) =="
    python3 -I -B scripts/test_check_a2947_captures.py | tail -1
    python3 -I -B scripts/test_a2947_analyze.py | tail -1
}

# One command per run: the console ring keeps only the newest characters, so
# the workload is a single staged script and nothing is typed while it runs
# (sync + shutdown are inside the script).
build_keys() {
    local k=""
    k+=$'\r{w:300}\r{w:300}'
    # A2-947: the first attempt typed a literal backslash-r here -- a stray
    # single-quoted '\r' beside a $'...' string -- and the guest sat at the
    # prompt for 780 emulated seconds.  The guard below is why this costs no
    # second boot: a literal backslash-r or a missing Return fails the stage.
    k+="msh /root/$SCRIPT"$'\r'
    case "$k" in
        *'\r'*) echo "build_keys: literal backslash-r in the keys" >&2; return 1 ;;
    esac
    case "$k" in
        *$'\r'*) ;;
        *) echo "build_keys: no Return in the keys" >&2; return 1 ;;
    esac
    printf '%s' "$k"
}

run() {
    local dir="$RUN" cname emu i frame=0 mockpx gwport teepx
    local xdisp; xdisp=$(cat "$OUT/xdisp.txt")
    mockpx=$((6000 + xdisp)); gwport=$((20000 + RANDOM % 12000)); teepx=$((gwport + 1))
    rm -rf "$dir" 2>/dev/null || true
    emu_container_new cname
    mkdir -p "$dir" "$OUT/peers"
    rm -f "$OUT/peers/mock-x11.json" "$OUT/peers/mock-x11.log" "$OUT/peers/netgw.log" "$OUT/peers/tee.log"
    say "== run: mock X11 127.0.0.1:$mockpx; tee 127.0.0.1:$teepx -> a2netgw 127.0.0.1:$gwport =="
    python3 scripts/a2xterm-mock-x11.py --listen "127.0.0.1:$mockpx" --log "$OUT/peers/mock-x11.json" \
        --type0 'echo A2947-T0' --type1 'exit' --expect A2947-T0 \
        --timeout 5400 >"$OUT/peers/mock-x11.log" 2>&1 &
    MOCK_PID=$!
    # a loopback destination needs an explicit CIDR rule (policy.go:
    # AllowAddr); a host rule is silently refused
    "$A2GW" -v -listen "127.0.0.1:$gwport" -allow "127.0.0.1/32:$mockpx" \
        >"$OUT/peers/netgw.log" 2>&1 &
    GW_PID=$!
    sleep 0.5
    kill -0 "$MOCK_PID" 2>/dev/null || { echo "test-a2947-mame: mock X11 exited" >&2; exit 1; }
    kill -0 "$GW_PID" 2>/dev/null || { echo "test-a2947-mame: a2netgw exited" >&2; exit 1; }
    python3 scripts/a2xterm-serial-tee.py --listen "$teepx" --to "127.0.0.1:$gwport" \
        --log "$OUT/peers/tee.log" >"$OUT/peers/tee.out" 2>&1 &
    TEE_PID=$!
    sleep 0.5
    kill -0 "$TEE_PID" 2>/dev/null || { echo "test-a2947-mame: serial tee exited" >&2; exit 1; }

    local keys; keys=$(build_keys)
    local cmd=(scripts/emu-run.sh -n "$cname" -i "$CARD" -o "$dir" -p live
               -N host -P "$teepx" -d apple2ee -t 5400 -T 1
               -e A2_CAPS=off -e A2_KEY_DELAY=4300 -e A2_LIVE=1
               -e A2_RW_BANKS=64
               -e A2_SSC_FOLLOW_BAUD=2 -e A2_SSC_FLOW=2:rts
               -e "A2_PROFILE=$(rel "$dir")/trace"
               -e A2_PROFILE_START=mark:1 -e A2_PROFILE_STOP=mark:$((2 * WINDOWS))
               -e A2_PROFILE_MEM=io
               -e "A2_KEYS=$keys")
    say "== run: 1 boot, a2prof windows 1..$((2 * WINDOWS)) ($VARIANT) =="
    printf 'MAME_ROMPATH=%q %q' "$MAME_ROMPATH" "${cmd[0]}" >"$OUT/run.cmd.txt"
    printf ' %q' "${cmd[@]:1}" >>"$OUT/run.cmd.txt"; printf '\n' >>"$OUT/run.cmd.txt"
    printf '# mock : python3 scripts/a2xterm-mock-x11.py --listen 127.0.0.1:%s --log %s/peers/mock-x11.json\n' "$mockpx" "$OUT" >>"$OUT/run.cmd.txt"
    printf '# netgw: %s -v -listen 127.0.0.1:%s -allow 127.0.0.1/32:%s\n' "$A2GW" "$gwport" "$mockpx" >>"$OUT/run.cmd.txt"
    "${cmd[@]}" >"$OUT/run.emu.log" 2>&1 &
    emu=$!
    MAME_RUNS=$((MAME_RUNS + 1))
    i=0
    while [ ! -d "$dir/cfg" ] && kill -0 "$emu" 2>/dev/null; do
        sleep 0.1; i=$((i + 1)); [ "$i" -gt 900 ] && break
    done
    cp "$OUT/run.cmd.txt" "$dir/cmd.txt"
    mkdir -p "$dir/ctl" "$dir/snaps"
    : >"$dir/transcript.txt"; : >"$dir/timing.log"
    local start why="" seen=0 boots=0 prev_boot=0
    start=$(date +%s)
    while kill -0 "$emu" 2>/dev/null; do
        if [ $(( $(date +%s) - start )) -gt "$WALL" ]; then why="wall cap"; break; fi
        mkdir -p "$dir/ctl" "$dir/snaps"
        touch "$dir/ctl/snap"
        i=0
        while [ ! -f "$dir/ctl/snap.done" ] && [ "$i" -lt 400 ]; do sleep 0.05; i=$((i + 1)); done
        [ -f "$dir/ctl/snap.done" ] || continue
        rm -f "$dir/ctl/snap.done"
        local png base boot_now
        for png in $(ls -t "$dir"/*.png 2>/dev/null || true); do
            frame=$((frame + 1))
            base="$dir/snaps/$(printf '%05d' "$frame")"
            mv "$png" "$base.png"
            "$A2SCREEN" -font "$A2SCREEN_FONT" "$base.png" >"$base.txt" 2>/dev/null || true
            cat "$base.txt" >>"$dir/transcript.txt"
            boot_now=0
            grep -q 'loading /boot/maux' "$base.txt" && boot_now=1
            if [ "$boot_now" = 1 ] && [ "$prev_boot" = 0 ]; then boots=$((boots + 1)); fi
            prev_boot=$boot_now
            grep -qE '^System halted -- it is safe to reset\.$' "$base.txt" && { seen=1; why="halt seen"; }
        done
        [ "$seen" = 1 ] && break
    done
    rm -f "$dir/ctl/snap.done"
    touch "$dir/ctl/exit" 2>/dev/null || true
    wait "$emu" 2>/dev/null || true
    kill "$MOCK_PID" 2>/dev/null || true; MOCK_PID=""
    kill "$GW_PID" 2>/dev/null || true; GW_PID=""
    kill "$TEE_PID" 2>/dev/null || true; TEE_PID=""
    sleep 0.3
    printf 'frames=%d why=%s boots=%d card-sha %s\n' "$frame" "${why:-time budget}" "$boots" "$(cat "$OUT/promoted-sha.txt")" >"$dir/summary.txt"
    if [ -s "$dir/trace" ]; then
        printf 'trace-bytes %s trace-lines %s\n' "$(stat -c %s "$dir/trace")" "$(wc -l < "$dir/trace")" >>"$dir/summary.txt"
        printf 'trace-marks %s\n' "$(grep -c ' 37C ' "$dir/trace" || true)" >>"$dir/summary.txt"
    else
        printf 'trace-bytes 0\n' >>"$dir/summary.txt"
    fi
    # host logs into the run dir (the peers wrote outside it: emu-run wipes -o)
    for f in mock-x11.json mock-x11.log netgw.log tee.log tee.out; do
        cp "$OUT/peers/$f" "$dir/$f" 2>/dev/null || true
    done
    say "  run: $frame captures, why=${why:-time budget}, boots=$boots, trace $(stat -c %s "$dir/trace" 2>/dev/null || echo 0) B, marks $(grep -c ' 37C ' "$dir/trace" 2>/dev/null || echo 0)"
}

postrun() {
    local dir="$RUN"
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
    fi
    local now
    now=$(sha256sum "$IMG" | cut -d' ' -f1)
    if [ "$now" = "$(cat "$OUT/promoted-sha.txt")" ]; then
        echo "promoted image identical" >>"$dir/postrun.txt"
    else
        echo "promoted image CHANGED $now" >>"$dir/postrun.txt"
    fi
    cat "$dir/postrun.txt"
    say "  containers left from this run: $(emu_container_left)"
}

analyze() {
    local dir="$RUN"
    [ -s "$dir/trace" ] || { say "  no trace in $dir"; return 0; }
    say "== a2prof (HOST, 0 boots) =="
    set +e
    python3 -I -B scripts/a2947-analyze.py --dir "$OUT" --run run1 --variant "$VARIANT" \
        --tree "$TREE" --kernel-lbl "$OUT/kernel.lbl" \
        --b59-elf "$TREE/build/direct/obj/b59.bin.elf" 2>&1 | tail -20
    set -e
}

score() {
    local dir="$RUN"
    say "== checks =="
    if [ ! -f "$dir/summary.txt" ]; then
        say "  FAIL no run under $dir"; FAILED=1; return
    fi
    set +e
    python3 "$ROOT/scripts/check-a2947-captures.py" "$OUT" --run run1 --variant "$VARIANT" \
        --expect-sha "$PIN" 2>&1 | tee "$dir/check.log"
    local rc=${PIPESTATUS[0]}
    set -e
    [ "$rc" = 0 ] || FAILED=1
    grep -q "promoted image identical" "$dir/postrun.txt" || { say "  FAIL the promoted image changed"; FAILED=1; }
}

if [ "$CHECK_ONLY" = 1 ]; then
    say "== check-only: re-running the checks on $OUT (0 MAME boots) =="
    A2M="$OUT/tools/a2minix"
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -o "$A2M" ./cmd/a2minix
    [ -f "$OUT/promoted-sha.txt" ] || printf '%s\n' "$PIN" > "$OUT/promoted-sha.txt"
    [ -f "$OUT/kernel.lbl" ] || python3 -I -B scripts/a2947-labels.py \
        "$TREE/build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt" "$OUT/kernel.lbl" >/dev/null
    analyze
    postrun
    score
    say "== MAME runs: 0 (--check-only) =="
    [ "$FAILED" = 0 ] && say "test-a2947-mame: PASS" || say "test-a2947-mame: FAIL"
    exit $FAILED
fi
stage
if [ "$STAGE" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-a2947-mame: --stage-only PASS"
    exit 0
fi
run
postrun
analyze
score
say "== MAME runs: $MAME_RUNS =="
[ "$FAILED" = 0 ] && say "test-a2947-mame: PASS" || say "test-a2947-mame: FAIL"
[ "$FAILED" = 0 ]
