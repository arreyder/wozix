#!/usr/bin/env bash
# N16 native `pkg` qualification runner (apps/maux/pkg.c + cmd/a2pkg index.txt).
# Mirror of scripts/test-pipe-atomicity.sh.
#
#   scripts/test-native-pkg.sh --stage-only
#       HOST-only preflight: build BIN/PKG (pkg.bin) and a two-package fixture
#       repo on a disposable copy of build/disks/maux-unix.po in
#       /tmp/wozix-n16.XXXXXX/n16.po -- one valid package (maux-llvm seq) and one
#       intentionally corrupt-SHA256 entry -- verify both BIN/PKG and
#       PKG/INDEX.TXT export byte-exactly, print the MAME command, and exit 0
#       WITHOUT starting Docker/MAME.
#
#   scripts/test-native-pkg.sh
#       Full run (needs the MAME reservation): boot n16.po and drive
#       `pkg list`, `pkg info seq`, `pkg install seq` (+ run /bin/seq),
#       `pkg install badpkg` (checksum mismatch expected), `pkg remove seq`.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
PKG_BIN="$ROOT/build/bin/maux-llvm/pkg.bin"
SEQ_BIN="$ROOT/build/bin/maux-llvm/seq.bin"

# Disposable source disk: env override, else the worktree, else the integ checkout.
MAUX_UNIX_DISK=${MAUX_UNIX_DISK:-}
if [[ -z $MAUX_UNIX_DISK ]]; then
    for c in "$ROOT/build/disks/maux-unix.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-unix.po"; do
        [[ -f $c ]] && { MAUX_UNIX_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_UNIX_DISK:-} ]] || { echo "test-native-pkg: no maux-unix.po (set MAUX_UNIX_DISK)" >&2; exit 1; }

STAGE_ONLY=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "test-native-pkg: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

# 1. The native client, the fixture package (both maux-llvm builds) and the
#    host index tool. build/ must exist before the toolchain stamp rule runs.
mkdir -p "$ROOT/build"
make "$PKG_BIN" "$SEQ_BIN" "$ROOT/build/tools/a2pkg" "$A2DISK" >/dev/null
[[ -f $PKG_BIN && -f $SEQ_BIN && -x $ROOT/build/tools/a2pkg && -x $A2DISK ]] || {
    echo "test-native-pkg: pkg/seq/a2pkg/a2disk artifacts missing" >&2; exit 1; }

# 2. Two-package fixture repo (name|version|size|sha256|relpath|summary).
WORK=$(mktemp -d /tmp/wozix-n16.XXXXXX)
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/n16.po"
cp "$MAUX_UNIX_DISK" "$DISK"

# corrupt fixture: different bytes than its index sha256 (size matches, so the
# checksum step -- not the size step -- is what rejects it).
cp "$SEQ_BIN" "$WORK/bad.bin"
printf '\0corrupt-fixture-payload' >>"$WORK/bad.bin"
SEQ_SHA=$(sha "$SEQ_BIN"); SEQ_SZ=$(stat -c%s "$SEQ_BIN")
BAD_WRONG_SHA=$(printf '0%.0s' {1..64})   # 64 hex chars, deliberately wrong
BAD_SZ=$(stat -c%s "$WORK/bad.bin")
{
    printf 'seq|1.0|%s|%s|FILES/SEQ|sequence numbers\n' "$SEQ_SZ" "$SEQ_SHA"
    printf 'badpkg|1.0|%s|%s|FILES/BAD|intentionally corrupt sha256\n' "$BAD_SZ" "$BAD_WRONG_SHA"
} >"$WORK/index.txt"

"$ACX" mkdir -d "$DISK" PKG >/dev/null 2>&1 || true
"$ACX" mkdir -d "$DISK" PKG/FILES >/dev/null 2>&1 || true
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n PKG "$PKG_BIN" >/dev/null
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=PKG/FILES -n SEQ "$SEQ_BIN" >/dev/null
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=PKG/FILES -n BAD "$WORK/bad.bin" >/dev/null
"$ACX" import -d "$DISK" --raw -t TXT --dir=PKG -n INDEX.TXT "$WORK/index.txt" >/dev/null
"$A2DISK" normalize "$DISK"

# 3. Directory listing + byte-exact export of the two checked files.
echo "== staged repo =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -E 'PKG|INDEX.TXT|SEQ|BAD' || true
echo "== byte-exact import/export check =="
for pair in "BIN/PKG:$PKG_BIN" "PKG/INDEX.TXT:$WORK/index.txt"; do
    path=${pair%%:*}
    src=${pair#*:}
    outname=$(printf '%s' "$path" | tr '/' '_')
    "$ACX" export --raw -d "$DISK" -o "$WORK/$outname" "$path"
    a=$(sha "$src")
    b=$(sha "$WORK/$outname")
    printf '%-15s import=%s export=%s\n' "$path" "$a" "$b"
    [[ "$a" == "$b" ]] || { echo "test-native-pkg: $path byte mismatch" >&2; exit 1; }
done

# 4. The MAME command Agent 2 would run (printed always; executed only in full mode).
mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -f 4500 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=3200 \
    -k $'pkg list\rpkg info seq\rpkg install seq\rseq 3\rpkg install badpkg\rpkg remove seq\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY)); then
    echo "test-native-pkg: --stage-only PASS (0 MAME invocations)"
    exit 0
fi

# 5. Full run.
[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -Fq 'Installed seq 1.0' "$WORK/run/screen80.txt"
grep -Fq 'checksum mismatch for badpkg' "$WORK/run/screen80.txt"
! grep -Fq 'pkg: not installed' "$WORK/run/screen80.txt"
echo "test-native-pkg: PASS (list/info/install/remove + checksum rejection)"
