#!/usr/bin/env bash
# A2-1685 bounded headless-MAME smoke: /bin/wpupred CLI, the 16 KiB
# bench against a host zlib oracle, and multi-window (>4 KiB) file CRC32
# (/bin/msh 46 KB, /bin/wpupred 14 KB) verified against the host
# zlib.crc32 of the exact card bytes -- on the workstation card.
#
#   scripts/test-a21685-wpupred-mame.sh [--card IMG] [--stage-only] [--check-only DIR]
#
# Exactly one boot in the scoped container a2-1685-smoke (0 leftovers);
# no /dev/ttyUSB0, no pushes.  --stage-only stages the card + guest
# script and prints the command (0 MAME invocations); --check-only
# re-scores a retained $OUT at 0 boots.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
export PYTHONDONTWRITEBYTECODE=1

IMG="${A21685_CARD:-$ROOT/build/disks/maux-direct-workstation.hdv}"
OUT="$ROOT/build/a21685-mame"
FRAMES="${A21685_FRAMES:-16000}"
SECS="${A21685_SECS:-420}"
STAGE_ONLY=0
CHECK_ONLY=""
while [ $# -gt 0 ]; do
    case "$1" in
        --card) IMG=$2; shift 2 ;;
        --stage-only) STAGE_ONLY=1; shift ;;
        --check-only) CHECK_ONLY=$2; shift 2 ;;
        *) echo "usage: $0 [--card IMG] [--stage-only] [--check-only DIR]" >&2; exit 2 ;;
    esac
done
if [ -n "$CHECK_ONLY" ]; then
    OUT="$CHECK_ONLY"
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21685-wpupred-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21685-wpupred-mame: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-a21685-wpupred-mame: no a2minix" >&2; exit 1; }
fi
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/a21685-wpupred.msh /root/a21685-wpupred.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/a21685-wpupred.msh >"$OUT/staged.msh" || { echo "staged script unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged.msh" scripts/a21685-wpupred.msh || { echo "staged script differs" >&2; exit 1; }
    # the authoritative guest bytes of the two multi-window test files
    "$A2M" cat "$CARD" /bin/msh >"$OUT/host-msh.bin" 2>/dev/null || true
    "$A2M" cat "$CARD" /bin/wpupred >"$OUT/host-wpupred.bin" 2>/dev/null || true
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    echo "host /bin/msh bytes: $(stat -c %s "$OUT/host-msh.bin" 2>/dev/null || echo 0)"
    echo "host /bin/wpupred bytes: $(stat -c %s "$OUT/host-wpupred.bin" 2>/dev/null || echo 0)"
fi
if ((STAGE_ONLY)); then
    echo "test-a21685-wpupred-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
EMU_CONTAINERS="a2-1685-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21685-wpupred-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21685-wpupred.msh\r'
    echo "run:  scripts/emu-run.sh -n a2-1685-smoke -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+msh>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n a2-1685-smoke -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21685-wpupred-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
fi

SC="$OUT/scorecard.txt"
: >"$SC"
FAILED=0
check() {
    if [ "$1" = 0 ]; then echo "  ok   $2" >>"$SC"; else echo "  FAIL $2 ${3:-}" >>"$SC"; FAILED=$((FAILED + 1)); fi
}
guest_text() {
    "$A2M" cat "$DISK" "$1" 2>/dev/null | python3 -c 'import sys;d=sys.stdin.buffer.read();d=bytes(b&0x7f for b in d).replace(b"\r", b"\n");sys.stdout.write(d.decode("ascii","replace"))'
}
# Host oracle for wpupred --bench: the same LCG pattern + zlib crc32.
wp_crc() {
    python3 - "$1" <<'PY'
import sys, zlib
size = int(sys.argv[1])
x = (0xA21670 * 2654435761 + 12345) & 0xFFFFFFFF
buf = bytearray()
for _ in range(size):
    x = (x * 1103515245 + 12345) & 0xFFFFFFFF
    buf.append((x >> 16) & 0xFF)
print("%08x" % (zlib.crc32(bytes(buf)) & 0xFFFFFFFF))
PY
}
# Host zlib.crc32 of a raw file (the exact guest bytes).
file_crc() {
    python3 - "$1" <<'PY'
import sys, zlib
with open(sys.argv[1], 'rb') as f:
    print("%08x" % (zlib.crc32(f.read()) & 0xFFFFFFFF))
PY
}

guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21685-done | grep -q 'A21685-DONE'
check $? "guest script reached A21685-DONE (sentinel)"

s="$(guest_text /root/a21685-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }

[ "$(rc_of H)" = 0 ] && guest_text /root/a21685-help | grep -q 'usage: wpupred'
check $? "wpupred -h prints usage, rc=0 [H=$(rc_of H)]"

b4="$(guest_text /root/a21685-b4096)"
crc4="$(echo "$b4" | sed -n 's/.*crc=\([0-9a-f]\{8\}\).*/\1/p' | head -1)"
[ "$(rc_of B)" = 0 ] && echo "$b4" | grep -q 'size=4096 path=sw' \
    && echo "$b4" | grep -q 'card=absent'
check $? "wpupred --bench 4096 rc=0, software, absent card [B=$(rc_of B)]"
[ -n "$crc4" ] && [ "$crc4" = "$(wp_crc 4096)" ]
check $? "bench 4096 crc matches the host zlib oracle ($crc4)"

b16="$(guest_text /root/a21685-b16384)"
crc16="$(echo "$b16" | sed -n 's/.*crc=\([0-9a-f]\{8\}\).*/\1/p' | head -1)"
[ "$(rc_of B16)" = 0 ] && echo "$b16" | grep -q 'size=16384 path=sw' \
    && echo "$b16" | grep -q 'card=absent'
check $? "wpupred --bench 16384 rc=0, software [B16=$(rc_of B16)]"
[ -n "$crc16" ] && [ "$crc16" = "$(wp_crc 16384)" ]
check $? "bench 16384 (multi-window) crc matches the host oracle ($crc16)"

m="$(guest_text /root/a21685-msh)"
crc_m="$(echo "$m" | sed -n 's/^\([0-9a-f]\{8\}\).*/\1/p' | head -1)"
[ "$(rc_of M)" = 0 ] && echo "$m" | grep -q '/bin/msh'
check $? "wpupred /bin/msh rc=0 with a digest [M=$(rc_of M)]"
host_m=""
[ -s "$OUT/host-msh.bin" ] && host_m="$(file_crc "$OUT/host-msh.bin")"
[ -n "$crc_m" ] && [ -n "$host_m" ] && [ "$crc_m" = "$host_m" ]
check $? "multi-window /bin/msh crc matches host zlib.crc32 ($crc_m vs ${host_m:-n/a})"

mn="$(guest_text /root/a21685-msh-no)"
crc_mn="$(echo "$mn" | sed -n 's/^\([0-9a-f]\{8\}\).*/\1/p' | head -1)"
[ "$(rc_of MN)" = 0 ] && [ -n "$crc_mn" ] && [ "$crc_mn" = "$crc_m" ]
check $? "WOZIX_NO_OFFLOAD /bin/msh digest is identical ($crc_mn)"

self="$(guest_text /root/a21685-self)"
crc_s="$(echo "$self" | sed -n 's/^\([0-9a-f]\{8\}\).*/\1/p' | head -1)"
[ "$(rc_of S)" = 0 ] && echo "$self" | grep -q '/bin/wpupred'
check $? "wpupred /bin/wpupred rc=0 with a digest [S=$(rc_of S)]"
host_s=""
[ -s "$OUT/host-wpupred.bin" ] && host_s="$(file_crc "$OUT/host-wpupred.bin")"
[ -n "$crc_s" ] && [ -n "$host_s" ] && [ "$crc_s" = "$host_s" ]
check $? "multi-window /bin/wpupred crc matches host zlib.crc32 ($crc_s vs ${host_s:-n/a})"

echo "== outputs (informational) ==" >>"$SC"
echo "$b4" >>"$SC"
echo "$b16" >>"$SC"
echo "$m" >>"$SC"
echo "$mn" >>"$SC"
echo "$self" >>"$SC"
echo "== console (informational) ==" >>"$SC"
[ -f "$OUT/run/screen.txt" ] && grep -E 'msh\$|A21685|System halted' "$OUT/run/screen.txt" | head -6 >>"$SC" || true
echo >>"$SC"
echo "== scorecard =="
cat "$SC"
if [ "$FAILED" = 0 ]; then
    echo "test-a21685-wpupred-mame: PASS"
    exit 0
fi
echo "test-a21685-wpupred-mame: FAIL ($FAILED)"
exit 1
