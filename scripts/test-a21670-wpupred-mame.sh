#!/usr/bin/env bash
# A2-1670 bounded headless-MAME smoke: /bin/wpupred CLI help, the
# deterministic bench (exact CRC32 against a host zlib oracle), file
# CRC32 with the WOZIX_NO_OFFLOAD switch, and the absent-card software
# fallback, on the workstation card.
#
#   scripts/test-a21670-wpupred-mame.sh [--card IMG] [--stage-only] [--check-only DIR]
#
# Exactly one boot in the scoped container a2-1670-smoke (0 leftovers);
# no /dev/ttyUSB0, no pushes.  --stage-only stages the card + guest
# script and prints the command (0 MAME invocations); --check-only
# re-scores a retained $OUT at 0 boots.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
export PYTHONDONTWRITEBYTECODE=1

IMG="${A21670_CARD:-$ROOT/build/disks/maux-direct-workstation.hdv}"
OUT="$ROOT/build/a21670-mame"
FRAMES="${A21670_FRAMES:-16000}"
SECS="${A21670_SECS:-420}"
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
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21670-wpupred-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21670-wpupred-mame: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-a21670-wpupred-mame: no a2minix" >&2; exit 1; }
fi
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/a21670-wpupred.msh /root/a21670-wpupred.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/a21670-wpupred.msh >"$OUT/staged.msh" || { echo "staged script unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged.msh" scripts/a21670-wpupred.msh || { echo "staged script differs" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
fi
if ((STAGE_ONLY)); then
    echo "test-a21670-wpupred-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
EMU_CONTAINERS="a2-1670-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21670-wpupred-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21670-wpupred.msh\r'
    echo "run:  scripts/emu-run.sh -n a2-1670-smoke -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+msh>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n a2-1670-smoke -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21670-wpupred-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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

guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21670-done | grep -q 'A21670-DONE'
check $? "guest script reached A21670-DONE (sentinel)"

s="$(guest_text /root/a21670-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }

[ "$(rc_of H)" = 0 ] && guest_text /root/a21670-help | grep -q 'usage: wpupred'
check $? "wpupred -h prints usage, rc=0 [H=$(rc_of H)]"

b1="$(guest_text /root/a21670-b4096a)"
b2="$(guest_text /root/a21670-b4096b)"
crc_a="$(echo "$b1" | sed -n 's/.*crc=\([0-9a-f]\{8\}\).*/\1/p' | head -1)"
crc_b="$(echo "$b2" | sed -n 's/.*crc=\([0-9a-f]\{8\}\).*/\1/p' | head -1)"
[ "$(rc_of B)" = 0 ] && [ "$(rc_of B2)" = 0 ] && echo "$b1" | grep -q 'size=4096 path=sw' \
    && echo "$b1" | grep -q 'card=absent'
check $? "wpupred --bench rc=0, size=4096, software path, absent card [B=$(rc_of B)]"
[ -n "$crc_a" ] && [ "$crc_a" = "$crc_b" ]
check $? "two default runs are deterministic ($crc_a == $crc_b)"
[ -n "$crc_a" ] && [ "$crc_a" = "$(wp_crc 4096)" ]
check $? "bench 4096 crc matches the host zlib oracle ($crc_a)"

c1="$(guest_text /root/a21670-b1024)"
crc_1="$(echo "$c1" | sed -n 's/.*crc=\([0-9a-f]\{8\}\).*/\1/p' | head -1)"
[ "$(rc_of B1)" = 0 ] && echo "$c1" | grep -q 'size=1024 path=sw'
check $? "wpupred --bench 1024 rc=0 [B1=$(rc_of B1)]"
[ -n "$crc_1" ] && [ "$crc_1" = "$(wp_crc 1024)" ]
check $? "bench 1024 crc matches the host zlib oracle ($crc_1)"

no="$(guest_text /root/a21670-bno)"
[ "$(rc_of BN)" = 0 ] && echo "$no" | grep -q 'size=512 path=sw'
check $? "wpupred --no-offload --bench 512 rc=0, software [BN=$(rc_of BN)]"

f="$(guest_text /root/a21670-files)"
ndig="$(echo "$f" | grep -cE '^[0-9a-f]{8}  ')"
[ "$(rc_of F)" = 0 ] && [ "$ndig" = 2 ]
check $? "wpupred /bin/true /bin/msh rc=0 with two digests [F=$(rc_of F)]"
d_true="$(echo "$f" | sed -n 's/^\([0-9a-f]\{8\}\).*\/bin\/true$/\1/p' | head -1)"
d_msh="$(echo "$f" | sed -n 's/^\([0-9a-f]\{8\}\).*\/bin\/msh$/\1/p' | head -1)"
[ -n "$d_true" ] && [ -n "$d_msh" ] && [ "$d_true" != "$d_msh" ]
check $? "file digests are present and distinct (true=$d_true msh=$d_msh)"

fn="$(guest_text /root/a21670-fileno)"
d_true_no="$(echo "$fn" | sed -n 's/^\([0-9a-f]\{8\}\).*/\1/p' | head -1)"
[ "$(rc_of FN)" = 0 ] && [ -n "$d_true_no" ] && [ "$d_true_no" = "$d_true" ]
check $? "WOZIX_NO_OFFLOAD path gives the same /bin/true digest ($d_true_no)"

m="$(guest_text /root/a21670-miss)"
[ "$(rc_of M)" != 0 ] && [ "$(rc_of M)" != "" ] && echo "$m" | grep -q 'cannot open'
check $? "missing file -> nonzero rc and 'cannot open' [M=$(rc_of M)]"

echo "== bench output (informational) ==" >>"$SC"
echo "$b1" >>"$SC"
echo "$b2" >>"$SC"
echo "$c1" >>"$SC"
echo "$no" >>"$SC"
echo "$f" >>"$SC"
echo "$fn" >>"$SC"
echo "$m" >>"$SC"
echo "== console (informational) ==" >>"$SC"
[ -f "$OUT/run/screen.txt" ] && grep -E 'msh\$|A21670|System halted' "$OUT/run/screen.txt" | head -6 >>"$SC" || true
echo >>"$SC"
echo "== scorecard =="
cat "$SC"
if [ "$FAILED" = 0 ]; then
    echo "test-a21670-wpupred-mame: PASS"
    exit 0
fi
echo "test-a21670-wpupred-mame: FAIL ($FAILED)"
exit 1
