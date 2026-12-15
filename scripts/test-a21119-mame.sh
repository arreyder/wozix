#!/usr/bin/env bash
# test-a21119-mame.sh -- A2-1119: bounded headless MAME qualification of the
# A2-1108 top-of-RAM RamWorks placement (one ws.hdv, 64 / 8 / 4 banks).
#
# The card is a2-1108's built workstation image; each boot uses the SAME
# image with a different A2_RW_BANKS mask (harness.lua's RamWorks bank-number
# model: bank b selects b mod N, the aliasing a smaller card shows):
#
#   * Boot 1 (64 banks): VFS = bank 63, tmpfs = bank 61; /tmp lives in the
#     tmpfs (the file is NOT on the Minix volume after the run).
#   * Boot 2 (8 banks): VFS = bank 7, tmpfs = bank 5; same tmpfs oracle.
#   * Boot 3 (4 banks): VFS = bank 3, tmpfs off ($53=0); /tmp falls through
#     to Minix and the file IS on the volume after the run -- and the single
#     process bank (2 besides pid 1) still runs every foreground command.
#
# The guest work is one staged script (/root/a21119.msh) run as a single
# typed command, so nothing depends on OCR of transient screen output under
# -nothrottle (the A2-996/A2-1046 lesson): keys are typed at frame counts,
# results are read from /root/a21119.log on the card and from MAME memory
# dumps ($0052-$0054, the placement plane) taken when the boot ends.
#
# usage: test-a21119-mame.sh [--banks 64|8|4|all] [--stage-only] [--check-only] [--extract-only]
#          [--out DIR] [--image PATH] [--pin SHA]
#          [--frames N] [--wall SECS] [--speed N] [--keys-wait FRAMES]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
. "$ROOT/scripts/lib/emu-container.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1

IMG=${A21119_IMG:-$ROOT/build/workstation-test/ws.hdv}
OUT="$ROOT/build/a21119-mame"
BANKS=all
STAGE=0
CHECK_ONLY=0
EXTRACT_ONLY=0
PIN=""
FRAMES=14000
WALL=600
SPEED=""
KEYS_WAIT=2400
while [ $# -gt 0 ]; do
    case "$1" in
        --banks) BANKS=$2; shift 2 ;;
        --stage-only) STAGE=1; shift ;;
        --check-only) CHECK_ONLY=1; shift ;;
        --extract-only) EXTRACT_ONLY=1; shift ;;
        --out) OUT=$2; shift 2 ;;
        --image) IMG=$2; shift 2 ;;
        --pin) PIN=$2; shift 2 ;;
        --frames) FRAMES=$2; shift 2 ;;
        --wall) WALL=$2; shift 2 ;;
        --speed) SPEED=$2; shift 2 ;;
        --keys-wait) KEYS_WAIT=$2; shift 2 ;;
        *) echo "usage: $0 [--banks 64|8|4|all] [--stage-only] [--check-only] [--extract-only] [--out DIR] [--image PATH] [--pin SHA] [--frames N] [--wall SECS] [--speed N] [--keys-wait FRAMES]" >&2; exit 2 ;;
    esac
done
case "$BANKS" in all|64|8|7|4) ;; *) echo "test-a21119-mame: --banks must be all|64|8|7|4" >&2; exit 2 ;; esac
case "$OUT" in "$ROOT"/*) ;; *) echo "test-a21119-mame: --out must be under \$ROOT" >&2; exit 2 ;; esac
[ -f "$IMG" ] || { echo "test-a21119-mame: no image $IMG" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { mkdir -p "$(dirname "$A2M")"; GOFLAGS=-buildvcs=false go build -o "$A2M" ./cmd/a2minix; }

# The container mounts $ROOT at /work, so the ROMs must live under it.
romsrc=""
for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" "$(dirname "$ROOT")/wozix/roms/mame"; do
    [ -d "$c/apple2ee" ] && { romsrc=$c; break; }
done
[ -n "$romsrc" ] || { echo "test-a21119-mame: no MAME ROMs (apple2ee) found" >&2; exit 1; }
if [ ! -d "$OUT/roms/mame/apple2ee" ] || ! cmp -s "$romsrc/apple2ee"/*.chr "$OUT/roms/mame/apple2ee"/*.chr 2>/dev/null; then
    mkdir -p "$OUT/roms"
    rm -rf "$OUT/roms/mame"
    cp -a "$romsrc" "$OUT/roms/mame"
fi
export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
echo "  roms: $MAME_ROMPATH (from $romsrc)"

if [ "$CHECK_ONLY" = 1 ]; then
    if [ -n "$PIN" ]; then
        python3 -I -B "$ROOT/scripts/check-a21119-captures.py" --dir "$OUT" --image "$IMG" --pin "$PIN"
    else
        python3 -I -B "$ROOT/scripts/check-a21119-captures.py" --dir "$OUT" --image "$IMG"
    fi
    exit $?
fi

[ -n "$PIN" ] || PIN=$(sha256sum "$IMG" | cut -d' ' -f1)
SRC_BEFORE=$(sha256sum "$IMG" | cut -d' ' -f1)
FAILED=0
RUNS=0

say() { printf '%s\n' "$@"; }

card_pins() { # card -> pins.txt
    local card=$1 out=$2
    {
        echo "card $(sha256sum "$card" | cut -d' ' -f1)"
        echo "boot/maux $(sha256sum <($A2M cat "$card" /boot/maux) | cut -d' ' -f1)"
        $A2M cat "$card" /boot/maux > "$out/a2k.bin"
        python3 - "$out/a2k.bin" <<'PY'
import struct, sys, hashlib
d=open(sys.argv[1],'rb').read()
print("a2k version", d[4], "segments", d[5], "entry $%04X" % struct.unpack('<H',d[6:8])[0])
off=16+8*d[5]
for i in range(d[5]):
    t,b,a,l=struct.unpack('<BBHH',d[16+8*i:16+8*i+6])
    blob=d[off:off+l]; off += (l+511)&~511
    print("  seg%d type=%d bank=%d $%04X len=%d sha %s" % (i,t,b,a,l,hashlib.sha256(blob).hexdigest()[:16]))
PY
    } > "$out/pins.txt"
}

stage_boot() { # banks
    local b=$1 dir="$OUT/boot-$b"
    mkdir -p "$dir"
    cp "$IMG" "$dir/card.hdv"
    "$A2M" put "$dir/card.hdv" "$ROOT/scripts/a21119-smoke.msh" /root/a21119.msh --mode 0755 >/dev/null
    "$A2M" cat "$dir/card.hdv" /root/a21119.msh | grep -q A21119-DONE || { echo "  staged script unreadable"; return 1; }
    card_pins "$dir/card.hdv" "$dir"
    say "  staged $dir/card.hdv (banks=$b)"
}

run_boot() { # banks
    local b=$1 dir="$OUT/boot-$b"
    local k=""
    k+=$'\r{w:600}\r{w:600}'
    k+=$'msh /root/a21119.msh\r{w:'"$KEYS_WAIT"'}'
    local args=(-i "$dir/card.hdv" -o "$dir/run" -p target -d apple2ee
                -f "$FRAMES" -t "$WALL" -m "0052:3,0300:100"
                -e A2_CAPS=off -e A2_KEY_DELAY=600 -e A2_KEY_MODE=fields
                -e "A2_RW_BANKS=$b" -e "A2_KEYS=$k"
                -e A2_BANKDUMPS=1:1200:20)
    [ -n "$SPEED" ] && args+=(-T "$SPEED")
    printf 'scripts/emu-run.sh' > "$dir/run.cmd.txt"
    printf ' %q' "${args[@]}" >> "$dir/run.cmd.txt"; printf '\n' >> "$dir/run.cmd.txt"
    emu_container_new CNAME
    scripts/emu-run.sh -n "$CNAME" "${args[@]}" > "$dir/runner.log" 2>&1
    local rc=$?
    emu_container_cleanup
    echo "  emu-run rc=$rc -> $dir/run/result.json"
    extract_boot "$b"
    return 0
}

extract_boot() { # banks: re-read the booted volume (also used by --extract-only)
    local b=$1 dir="$OUT/boot-$b" disk="$OUT/boot-$b/run/disk.hdv"
    [ -f "$disk" ] || return 1
    "$A2M" cat "$disk" /root/a21119.log > "$dir/guest.log" 2> "$dir/guest.log.err" || true
    "$A2M" cat "$disk" /var/log/dmesg > "$dir/dmesg.log" 2>/dev/null || true
    if "$A2M" cat "$disk" /tmp/a21119-tmp > "$dir/tmpfile.txt" 2> "$dir/tmpfile.err"; then
        echo "tmpfile-cat rc=0" > "$dir/tmpfile.rc"
    else
        rm -f "$dir/tmpfile.txt"
        echo "tmpfile-cat rc!=0" > "$dir/tmpfile.rc"
    fi
    "$A2M" ls "$disk" /tmp > "$dir/tmp-ls.txt" 2>&1 || true
    if command -v fsck.minix >/dev/null 2>&1; then
        fsck.minix -f "$dir/run/disk.hdv" > "$dir/fsck-minix.log" 2>&1 || true
        echo "fsck.minix rc=$?" >> "$dir/fsck-minix.log"
    else
        echo "fsck.minix: absent" > "$dir/fsck-minix.log"
    fi
    "$A2M" fsck "$dir/run/disk.hdv" > "$dir/a2minix-fsck.log" 2>&1 || true
    echo "a2minix fsck rc=$?" >> "$dir/a2minix-fsck.log"
    echo "booted-after $(sha256sum "$dir/run/disk.hdv" | cut -d' ' -f1)" >> "$dir/pins.txt"
    return 0
}

if [ "$EXTRACT_ONLY" = 1 ]; then
    for b in 64 8 7 4; do
        case "$BANKS" in all|"$b") ;; *) continue ;; esac
        say "== A2-1119 re-extract: $b banks (0 boots) =="
        extract_boot "$b" || FAILED=1
    done
fi
for b in 64 8 7 4; do
    case "$BANKS" in all|"$b") ;; *) continue ;; esac
    [ "$EXTRACT_ONLY" = 1 ] && continue
    say "== A2-1119 boot: $b banks =="
    stage_boot "$b" || { FAILED=1; continue; }
    if [ "$STAGE" = 1 ]; then continue; fi
    RUNS=$((RUNS + 1))
    run_boot "$b"
done

SRC_AFTER=$(sha256sum "$IMG" | cut -d' ' -f1)
[ "$SRC_BEFORE" = "$SRC_AFTER" ] || { say "SOURCE CARD CHANGED: $SRC_BEFORE -> $SRC_AFTER"; FAILED=1; }
{ echo "source sha $SRC_BEFORE"; echo "source after $SRC_AFTER"; echo "pinned $PIN"
  if [ "$SRC_BEFORE" = "$SRC_AFTER" ]; then echo "source state: byte-identical"; else echo "source state: CHANGED"; fi
} > "$OUT/source-state.txt"
say "  source card $( [ "$SRC_BEFORE" = "$SRC_AFTER" ] && echo byte-identical || echo CHANGED )"

if [ "$RUNS" -gt 0 ]; then
    say "== A2-1119 checks (0 boots) =="
    python3 -I -B "$ROOT/scripts/check-a21119-captures.py" --dir "$OUT" --image "$IMG" --pin "$PIN" || FAILED=1
fi
say "test-a21119-mame: $([ $FAILED = 0 ] && echo PASS || echo FAIL) (MAME runs: $RUNS)"
exit $FAILED
