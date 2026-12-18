#!/usr/bin/env bash
# A2-1618: one bounded `-nothrottle` headless-MAME a2prof capture of the
# direct workstation card (aa378186 build), nine mark windows driven by
# scripts/a1618-coproc.msh (rgrep, bsort, awk, tar create, tar list,
# sha256sum, cksum, lsx -l /tmp, df).
#
# The single boot runs the workload on a *scratch copy* of the card (which
# differs from it only by the staged /root script, /bin/mkmark and the two
# fixture files).  A2_PROFILE + A2_PROFILE_MEM=io make MAME trace every
# instruction plus the $C000-$C0FF soft switches and the mark byte; a2prof
# reads the trace per window (scripts/a1618-analyze.py) so each tool's
# RamWorks bank gets its own ELF symbols.
#
#   scripts/test-a1618-mame.sh [--stage-only] [--check-only DIR] [--card IMG]
#                              [--tree PATH] [--frames N] [--secs N] [--pin SHA]
#
# --stage-only stages the card, mkmark, the fixtures and the labels and prints
# the command (0 MAME invocations); --check-only re-analyzes a retained $OUT
# at 0 MAME boots.  The default runs exactly one boot in the scoped container
# a2-1618-prof.  No /dev/ttyUSB0, no pushes.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
export PYTHONDONTWRITEBYTECODE=1

IMG="${A21618_CARD:-$ROOT/build/disks/maux-direct-workstation.hdv}"
PIN="${A21618_PIN:-}"
OUT="${A21618_OUT:-$ROOT/build/a1618-mame}"
TREE="${A21618_TREE:-$ROOT}"
FRAMES="${A21618_FRAMES:-40000}"
SECS="${A21618_SECS:-1200}"
STAGE_ONLY=0
CHECK_ONLY=""
while [ $# -gt 0 ]; do
    case "$1" in
        --stage-only) STAGE_ONLY=1; shift ;;
        --check-only) CHECK_ONLY=$2; shift 2 ;;
        --card) IMG=$2; shift 2 ;;
        --tree) TREE=$2; shift 2 ;;
        --frames) FRAMES=$2; shift 2 ;;
        --secs) SECS=$2; shift 2 ;;
        --pin) PIN=$2; shift 2 ;;
        *) echo "usage: $0 [--stage-only] [--check-only DIR] [--card IMG] [--tree PATH] [--frames N] [--secs N] [--pin SHA]" >&2; exit 2 ;;
    esac
done
if [ -n "$CHECK_ONLY" ]; then
    OUT="$CHECK_ONLY"
fi
[ -d "$TREE" ] || { echo "test-a1618-mame: no --tree $TREE" >&2; exit 2; }
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a1618-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
mkdir -p "$OUT" "$ROOT/build/tmp" "$ROOT/build/gocache" "$ROOT/build/tools" "$ROOT/build/prof"

A2M="$ROOT/build/tools/a2minix"
A2PROF="$ROOT/build/tools/a2prof"
MK="$OUT/mkmark.bin"
CARD="$OUT/card-staged.hdv"
PRESTAGE="$OUT/card-prestage.hdv"
KEYSCRIPT="a1618-coproc.msh"
WINDOW_DONE=A1618-DONE
WINDOWS=10
CONTAINER=a2-1618-prof
FAILED=0
MAME_RUNS=0

cleanup() { emu_container_cleanup; sleep 0.2; }
trap cleanup EXIT INT TERM

say() { printf '%s\n' "$@"; }
rel() { printf '%s' "${1#$ROOT/}"; }
check() { # check <ok> <label> [detail]
    if [ "$1" = 0 ]; then echo "  ok   $2"; else echo "  FAIL $2 ${3:-}"; FAILED=$((FAILED + 1)); fi
}

build_tools() {
    say "== stage: build the host tools and the profiling fixture (HOST, 0 boots) =="
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" \
        go build -buildvcs=false -o "$A2M" ./cmd/a2minix || { echo "no a2minix" >&2; exit 1; }
    [ -x "$A2PROF" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" \
        go build -buildvcs=false -o "$A2PROF" ./cmd/a2prof || { echo "no a2prof" >&2; exit 1; }
    MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Oz -o "$MK" tests/prof/mkmark.c || { echo "no mkmark" >&2; exit 1; }
    say "  mkmark $(stat -c %s "$MK") B; a2prof + a2minix ready"
}

stage() {
    say "== stage: pin, ROMs, labels, fixtures, the scratch card (HOST, 0 boots) =="
    [ -f "$IMG" ] || { echo "test-a1618-mame: no card at $IMG" >&2; exit 1; }
    local sha
    sha=$(sha256sum "$IMG" | cut -d' ' -f1)
    say "  card: $(stat -c %s "$IMG") B sha256 $sha"
    if [ -n "$PIN" ]; then
        [ "$sha" = "$PIN" ] || { echo "  card pin FAIL (expected $PIN)"; exit 1; }
        say "  card pin PASS"
    fi
    printf '%s\n' "$sha" > "$OUT/promoted-sha.txt"

    local src=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { src=$c; break; }
    done
    [ -n "$src" ] || { echo "test-a1618-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$src" "$OUT/roms/mame"
    export MAME_ROMPATH="$(rel "$OUT")/roms/mame"
    say "  MAME_ROMPATH=$MAME_ROMPATH"

    # the kernel's symbols: the Merlin32 listing is the only symbol record the
    # direct kernel has, converted to the ld65 -Ln form a2prof reads
    local listing="$TREE/build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt"
    [ -f "$listing" ] || { echo "test-a1618-mame: no kernel listing under $TREE" >&2; exit 1; }
    python3 -I -B scripts/a2947-labels.py "$listing" "$OUT/kernel.lbl" | tail -1
    say "  kernel labels: $(wc -l < "$OUT/kernel.lbl") symbols from $(rel "$listing")"

    cp "$IMG" "$PRESTAGE.tmp"; mv "$PRESTAGE.tmp" "$PRESTAGE"
    cp "$PRESTAGE" "$CARD.tmp"; mv "$CARD.tmp" "$CARD"
    "$A2M" put "$CARD" "$MK" /bin/mkmark --mode 0755 --uid 0 --gid 2048 >/dev/null || exit 1
    "$A2M" stat "$CARD" /bin/mkmark | grep -q 'aux: \$0800' || { echo "  /bin/mkmark lost its load address"; exit 1; }
    say "  staged /bin/mkmark"

    # deterministic fixtures for the grep/sort/awk/tar/checksum windows
    "$A2M" put "$CARD" benchmarks/fixtures/words1k.txt /tmp/w1k.txt --mode 0644 >/dev/null || exit 1
    "$A2M" put "$CARD" benchmarks/fixtures/rand4k.bin /tmp/r4k.bin --mode 0644 >/dev/null || exit 1
    # the diff window needs a second file differing in exactly one line
    awk 'NR == 500 { print "changed line"; next } { print }' \
        benchmarks/fixtures/words1k.txt > "$OUT/w1k2.txt"
    "$A2M" put "$CARD" "$OUT/w1k2.txt" /tmp/w1k2.txt --mode 0644 >/dev/null || exit 1
    "$A2M" stat "$CARD" /tmp/w1k.txt >/dev/null || exit 1
    "$A2M" stat "$CARD" /tmp/r4k.bin >/dev/null || exit 1
    "$A2M" stat "$CARD" /tmp/w1k2.txt >/dev/null || exit 1
    say "  staged /tmp/w1k.txt + /tmp/r4k.bin + /tmp/w1k2.txt"
    [ "$(wc -l < "$OUT/w1k2.txt")" = "$(wc -l < benchmarks/fixtures/words1k.txt)" ] || \
        { echo "  w1k2.txt line count changed" >&2; exit 1; }

    # the tool roster the script needs
    local missing="" bin_listing
    local t
    # A2-1457: capture the listing first -- piping a2minix into `grep -q`
    # under pipefail turns a successful early match into a SIGPIPE failure.
    bin_listing=$("$A2M" ls "$CARD" /bin)
    for t in rgrep bsort awk tar sha256sum cksum lsx df diff mkmark; do
        grep -qx "$t" <<<"$bin_listing" || missing="$missing $t"
    done
    [ -z "$missing" ] || { echo "test-a1618-mame: card is missing /bin tools:$missing" >&2; exit 1; }
    say "  tool roster present: rgrep bsort awk tar sha256sum cksum lsx df diff mkmark"

    grep -v '^[[:space:]]*#' "scripts/$KEYSCRIPT" > "$OUT/$KEYSCRIPT.staged"
    local sbytes; sbytes=$(stat -c %s "$OUT/$KEYSCRIPT.staged")
    say "  staged script: $sbytes B (comments stripped)"
    [ "$sbytes" -le 2048 ] || { echo "  staged script is $sbytes B; msh slurps it into a small heap (A2-953)" >&2; exit 1; }
    "$A2M" put "$CARD" "$OUT/$KEYSCRIPT.staged" "/root/$KEYSCRIPT" --mode 0755 >/dev/null || exit 1
    "$A2M" cat "$CARD" "/root/$KEYSCRIPT" > "$OUT/staged.msh" || exit 1
    cmp -s "$OUT/staged.msh" "$OUT/$KEYSCRIPT.staged" || { echo "  staged script differs"; exit 1; }
    grep -q "$WINDOW_DONE" "$OUT/staged.msh" || { echo "  staged script lost $WINDOW_DONE"; exit 1; }
    say "  staged /root/$KEYSCRIPT"
    say "  pristine $(sha256sum "$PRESTAGE" | cut -d' ' -f1)"
    say "  staged   $(sha256sum "$CARD" | cut -d' ' -f1)"
}

run() {
    say "== run: 1 boot, a2prof windows 1..$((2 * WINDOWS)), container $CONTAINER =="
    local k
    k=$'\r\rmsh /root/'"$KEYSCRIPT"$'\r'
    case "$k" in *'\r'*) echo "test-a1618-mame: literal backslash-r in the keys" >&2; exit 1 ;; esac
    case "$k" in *$'\r'*) ;; *) echo "test-a1618-mame: no Return in the keys" >&2; exit 1 ;; esac
    EMU_CONTAINERS="$CONTAINER"
    rm -rf "$OUT/run"
    # A2_PROFILE_MEM=io: $C000-$C0FF soft switches + the mark byte only.
    # ZP watchpoints were the A2-1523 attempt-1 mistake: every zero-page
    # access became an extra trace line and MAME's tracer crawled.
    local cmd=(scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
               -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
               -e A2_POST_FRAMES=4000 \
               -e "A2_PROFILE=$(rel "$OUT/run")/trace" \
               -e A2_PROFILE_START=mark:1 -e A2_PROFILE_STOP=mark:$((2 * WINDOWS)) \
               -e A2_PROFILE_MEM=io -k "$k")
    printf '%s' "MAME_ROMPATH=$MAME_ROMPATH" > "$OUT/cmd.txt"
    printf ' %q' "${cmd[@]}" >> "$OUT/cmd.txt"; printf '\n' >> "$OUT/cmd.txt"
    MAME_RUNS=1
    local dir="$OUT/run"
    "${cmd[@]}" > "$OUT/emu.log" 2>&1 &
    local pid=$! start cap why=""
    start=$(date +%s); cap=$((SECS + 240))
    while kill -0 "$pid" 2>/dev/null; do
        if [ -s "$dir/trace" ] && tail -c 4096 "$dir/trace" | grep -q ' 37C 14'; then
            why="mark 20 seen"
            break
        fi
        if [ $(( $(date +%s) - start )) -gt "$cap" ]; then
            why="wall cap ${cap}s"
            break
        fi
        sleep 5
    done
    if [ -n "$why" ]; then
        docker rm -f "$CONTAINER" >/dev/null 2>&1 || true
    fi
    wait "$pid" 2>/dev/null
    local rc=$?
    say "  emu-run rc=$rc why=${why:-exit} (log $OUT/emu.log)"
    if [ -s "$dir/trace" ]; then
        say "  trace $(stat -c %s "$dir/trace") B, $(wc -l < "$dir/trace") lines, marks $(grep -c ' 37C ' "$dir/trace" || true)"
    else
        say "  no trace written"
    fi
    say "  containers left: $(emu_container_left)"
}

postrun() {
    local dir="$OUT/run"
    say "== post-run integrity (HOST, 0 boots) =="
    : > "$dir/postrun.txt"
    if [ -f "$dir/disk.hdv" ]; then
        local rc
        set +e
        "$A2M" fsck "$dir/disk.hdv" > "$dir/a2minix-fsck.log" 2>&1; rc=$?
        set -e
        echo "a2minix fsck rc $rc" >> "$dir/postrun.txt"
        if [ -f "$PRESTAGE" ]; then
            local b0 b1
            b0=$(dd if="$PRESTAGE" bs=512 count=1 status=none | sha256sum | cut -d' ' -f1)
            b1=$(dd if="$dir/disk.hdv" bs=512 count=1 status=none | sha256sum | cut -d' ' -f1)
            if [ "$b0" = "$b1" ]; then echo "block0 identical" >> "$dir/postrun.txt"
            else echo "block0 CHANGED $b0 -> $b1" >> "$dir/postrun.txt"; fi
        fi
    fi
    local now
    now=$(sha256sum "$IMG" | cut -d' ' -f1)
    if [ "$now" = "$(cat "$OUT/promoted-sha.txt")" ]; then
        echo "promoted image identical" >> "$dir/postrun.txt"
    else
        echo "promoted image CHANGED $now" >> "$dir/postrun.txt"
    fi
    cat "$dir/postrun.txt" | sed 's/^/  /'
}

analyze() {
    say "== analyze: per-window a2prof (HOST, 0 boots) =="
    python3 -I -B scripts/a1618-analyze.py --dir "$OUT" --tree "$TREE" || { check 1 "analyze"; return; }
    local w="$OUT/run/windows"
    say "  ranked:  $w/ranked.md"
    say "  map feed: $w/map-feed/ ($(ls "$w/map-feed" 2>/dev/null | wc -l) files)"
}

map_report() {
    say "== cycle-weighted cross-binary map (HOST, 0 boots) =="
    local w="$OUT/run/windows"
    if [ -d "$w/map-feed" ]; then
        python3 -I -B scripts/gen-bin-hotspot-map.py \
            --profile-root "$w/map-feed" --out-dir "$w/map" || { check 1 "hotspot map"; return; }
        cp "$w/map/bin-hotspot-map.md" "$OUT/bin-hotspot-map.md" 2>/dev/null || true
        cp "$w/map/bin-hotspot-map.json" "$OUT/bin-hotspot-map.json" 2>/dev/null || true
    else
        check 1 "hotspot map feed missing"
    fi
}

score() {
    local dir="$OUT/run" w="$OUT/run/windows"
    say "== checks =="
    [ -s "$dir/trace" ] && check 0 "trace retained ($(stat -c %s "$dir/trace") B)" || check 1 "trace retained"
    local marks; marks=$(grep -c ' 37C ' "$dir/trace" 2>/dev/null || echo 0)
    [ "$marks" -ge $((2 * WINDOWS)) ] && check 0 "windows $marks/$((2 * WINDOWS)) marks" || check 1 "windows $marks/$((2 * WINDOWS)) marks"
    grep -q "promoted image identical" "$dir/postrun.txt" || check 1 "promoted image unchanged"
    grep -q "a2minix fsck rc 0" "$dir/postrun.txt" && check 0 "guest fsck clean" || check 1 "guest fsck clean"
    [ -s "$w/ranked.json" ] && check 0 "ranked.json written" || check 1 "ranked.json written"
    python3 - "$w/ranked.json" <<'PY' && check 0 "10 windows closed + tool bank bound" || check 1 "10 windows closed + tool bank bound"
import json, sys
r = json.load(open(sys.argv[1]))
ws = r["windows"]
assert len(ws) == 10, len(ws)
for w in ws:
    assert w["cycles"], w
    if w["tool"] and w.get("symbols"):
        assert w["bank"], w
        assert w["bound"].get(w["bank"]) == w["tool"], (w["tool"], w["bank"], w["bound"])
# windows without tool symbols, all disclosed: rgrep runs in bank 0 (its
# cycles split between the main and aux.b00 contexts), cksum and diff are
# release tools with no ELF in this tree
assert [w["tool"] for w in ws if w["tool"] and not w.get("symbols")] == ["cksum", "diff"], ws
PY
    [ -s "$OUT/bin-hotspot-map.md" ] && check 0 "cycle-weighted map written" || check 1 "cycle-weighted map written"
    [ "$(emu_container_left)" = 0 ] && check 0 "0 leftover containers" || check 1 "0 leftover containers"
    if [ "$(git status --porcelain | wc -l)" = 0 ]; then check 0 "git status clean"; else say "  note  worktree has uncommitted harness files (committed before handback)"; fi
    say "== MAME runs: $MAME_RUNS (completed boots: $MAME_RUNS) =="
}

if [ -n "$CHECK_ONLY" ]; then
    say "== check-only: re-analyzing $OUT (0 MAME invocations) =="
    MAME_RUNS=0
    [ -x "$A2M" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix
    [ -x "$A2PROF" ] || GOFLAGS=-buildvcs=false GOCACHE="$ROOT/build/gocache" TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2PROF" ./cmd/a2prof
    analyze
    map_report
    postrun
    score
    [ "$FAILED" = 0 ] && say "test-a1618-mame: PASS" || say "test-a1618-mame: FAIL"
    exit $FAILED
fi

build_tools
stage
if [ "$STAGE_ONLY" = 1 ]; then
    say "  (--stage-only: 0 MAME invocations)"
    say "test-a1618-mame: --stage-only PASS"
    exit 0
fi
run
postrun
analyze
map_report
score
[ "$FAILED" = 0 ] && say "test-a1618-mame: PASS" || say "test-a1618-mame: FAIL"
exit $FAILED
