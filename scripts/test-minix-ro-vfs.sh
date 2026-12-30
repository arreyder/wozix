#!/usr/bin/env bash
# A2-545: HOST-only runner for the 65C02 read-only Minix v2 VFS core.
#
#   scripts/test-minix-ro-vfs.sh
#
# Builds cmd/a2minix, generates a Minix v2 image with it AND with real
# /sbin/mkfs.minix -2 -n 30, compiles + runs the gcc differential host test
# (byte-exact vs `a2minix cat`), then compiles os/maux/vfs/minix_ro.c with
# llvm-mos and records the .text/.rodata/.bss footprint. Zero MAME/Docker.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

export GOFLAGS="${GOFLAGS:--buildvcs=false}"

LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
[ -x "$LLVM/mos-common-clang" ] || { echo "test-minix-ro-vfs: llvm-mos (mos-common-clang) missing at $LLVM" >&2; exit 1; }
command -v /sbin/mkfs.minix >/dev/null || { echo "test-minix-ro-vfs: /sbin/mkfs.minix missing" >&2; exit 1; }

WORK=$(mktemp -d /tmp/wozix-545.XXXXXX)
trap 'rm -rf "$WORK"' EXIT

NAME30="0123456789abcdefghijklmnopqrst"   # exactly 30 chars (matches the C test)

echo "== build cmd/a2minix =="
mkdir -p "$ROOT/build"
go build -o "$WORK/a2minix" ./cmd/a2minix
echo "a2minix: $("$WORK/a2minix" 2>&1 | head -1)"

echo "== craft host files + image =="
printf 'hello from a2minix\n' > "$WORK/hello"
printf 'VIDMODE=80\nENABLE_DMESG=YES\n' > "$WORK/rc.conf"
: > "$WORK/empty"
printf 'thirty-character-filename-body\n' > "$WORK/n30"
printf 'boot messages\nservice start\n' > "$WORK/messages"
python3 - "$WORK/big" <<'PY'
import sys
open(sys.argv[1], 'wb').write(bytes(((i * 7 + 3) & 0xFF) for i in range(20 * 1024)))
PY
cat > "$WORK/manifest" <<EOF
$WORK/hello    /bin/hello       0755 0x2000
$WORK/rc.conf  /etc/rc.conf     0644
$WORK/empty    /bin/empty       0644
$WORK/n30      /tmp/$NAME30     0644
$WORK/messages /usr/log/messages 0644
$WORK/big      /usr/share/big   0644
EOF
"$WORK/a2minix" mkfs -2 -n 30 -i 352 -z 1024 "$WORK/host.img"
"$WORK/a2minix" import -v "$WORK/manifest" "$WORK/host.img"

dd if=/dev/zero of="$WORK/rev.img" bs=1024 count=1024 status=none
/sbin/mkfs.minix -2 -n 30 "$WORK/rev.img" >/dev/null

echo "== gcc differential host test =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/os/maux/vfs" \
    -o "$WORK/minix_ro_host_test" \
    "$ROOT/os/maux/vfs/minix_ro_host_test.c" "$ROOT/os/maux/vfs/minix_ro.c"
"$WORK/minix_ro_host_test" "$WORK" "$WORK/a2minix"

echo "== llvm-mos footprint (mos-common-clang -mcpu=mos65c02 -fno-lto) =="
for OPT in -Os -Oz; do
    OUT="$WORK/minix_ro${OPT}.o"
    "$LLVM/mos-common-clang" -mcpu=mos65c02 "$OPT" -fno-lto -Wall -Wextra -Werror \
        -ffunction-sections -fdata-sections -c -o "$OUT" "$ROOT/os/maux/vfs/minix_ro.c"
    echo "--- $OPT ---"
    "$LLVM/llvm-size" -A "$OUT"
    "$LLVM/llvm-size" -A "$OUT" | awk '
        /\.text/   { t += $2 }
        /\.rodata/ { r += $2 }
        /\.bss/    { b += $2 }
        END { printf "TOTAL(%s): .text=%d .rodata=%d .bss=%d bank59_headroom=%d\n", OPT, t, r, b, 65536-(t+r+b) }' OPT="$OPT"
done

echo "test-minix-ro-vfs: PASS (0 MAME)"
