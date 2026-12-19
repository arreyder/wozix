#!/usr/bin/env bash
# N16 native `pkg` qualification runner (apps/maux/pkg.c + cmd/a2pkg index.txt).
# Mirror of scripts/test-pipe-atomicity.sh.
#
#   scripts/test-native-pkg.sh --stage-only
#       HOST-only preflight: build BIN/PKG (pkg.bin) and a two-package fixture
#       repo on a disposable copy of build/disks/maux-unix.po in
#       $ROOT/build/emu/a2-n16.XXXXXX/n16.po -- one valid package (maux-llvm
#       seq) and one intentionally corrupt-SHA256 entry -- verify BIN/PKG and
#       USR/PKG/INDEX.TXT export byte-exactly, BIN/SEQ is absent, and print
#       the MAME command, then exit 0 WITHOUT starting Docker/MAME.
#
#   scripts/test-native-pkg.sh
#       Full run (needs the MAME reservation): boot n16.po and run the
#       CR-delimited driver TMP/TESTPKG.SH: `pkg list`, `pkg info seq`,
#       `pkg install seq` (+ run /bin/seq), `pkg install badpkg` (checksum
#       mismatch expected), `pkg remove seq`, then `seq 3` (must fail with
#       `sh: command not found`, proving removal).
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
EMU=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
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
# WORK lives under $ROOT/build/emu so Docker's `-v "$ROOT:/work"` mount
# reaches it (blocker 2E: /tmp sits outside that mount).
mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-n16.XXXXXX")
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

# The default repo is /usr/pkg (maux VR_TAB maps /usr; a top-level /pkg
# is unresolvable), so the fixture lives at USR/PKG with FILES beneath it.
# Index relpaths stay repo-relative (FILES/...), so `-d` overrides work.
"$ACX" mkdir -d "$DISK" USR >/dev/null 2>&1 || true
"$ACX" mkdir -d "$DISK" USR/PKG >/dev/null 2>&1 || true
"$ACX" mkdir -d "$DISK" USR/PKG/FILES >/dev/null 2>&1 || true
"$ACX" mkdir -d "$DISK" TMP >/dev/null 2>&1 || true
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n PKG "$PKG_BIN" >/dev/null
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=USR/PKG/FILES -n SEQ "$SEQ_BIN" >/dev/null
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=USR/PKG/FILES -n BAD "$WORK/bad.bin" >/dev/null
"$ACX" import -d "$DISK" --raw -t TXT --dir=USR/PKG -n INDEX.TXT "$WORK/index.txt" >/dev/null
# Blocker 2F: the source disk already ships /BIN/SEQ, which would make
# `seq 3` print 1/2/3 even when `pkg install seq` failed. Delete it.
"$ACX" delete -d "$DISK" BIN/SEQ >/dev/null 2>&1 || true
# CR-delimited ProDOS TXT driver (maux text files use CR line endings).
{
    printf 'pkg list\n'
    printf 'pkg info seq\n'
    printf 'pkg install seq\n'
    printf 'seq 3\n'
    printf 'pkg install badpkg\n'
    printf 'pkg remove seq\n'
    printf 'seq 3\n'
} >"$WORK/driver.lf"
tr '\n' '\r' <"$WORK/driver.lf" >"$WORK/driver.txt"
"$ACX" import -d "$DISK" --raw -t TXT --dir=TMP -n TESTPKG.SH "$WORK/driver.txt" >/dev/null
"$A2DISK" normalize "$DISK"

# 3. Directory listing + byte-exact export of the two checked files,
# plus presence/absence proofs for the runner-managed entries.
echo "== staged repo =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -E 'PKG|INDEX|SEQ|BAD|TESTPKG' || true
echo "== byte-exact import/export check =="
for pair in "BIN/PKG:$PKG_BIN" "USR/PKG/INDEX.TXT:$WORK/index.txt"; do
    path=${pair%%:*}
    src=${pair#*:}
    outname=$(printf '%s' "$path" | tr '/' '_')
    "$ACX" export --raw -d "$DISK" -o "$WORK/$outname" "$path"
    a=$(sha "$src")
    b=$(sha "$WORK/$outname")
    printf '%-19s import=%s export=%s\n' "$path" "$a" "$b"
    [[ "$a" == "$b" ]] || { echo "test-native-pkg: $path byte mismatch" >&2; exit 1; }
done

# 4. The MAME command Agent 2 would run (printed always; executed only in full mode).
# Single -k: one driver invocation, no TTY burst race (blocker 2F).
mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -f 12000 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=10700 \
    -k $'sh /tmp/testpkg.sh\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    # `acx list -r` prints name-only rows; depth is leading indentation
    # (depth1 = 2sp): BIN/PKG is `^    PKG BIN`, USR/PKG/FILES/SEQ is
    # `^        SEQ BIN`, and a surviving pre-existing BIN/SEQ would be
    # `^    SEQ BIN` — which USR/PKG/FILES/SEQ (8sp) can never match.
    printf '%s\n' "$listing" | grep -Eq '^    PKG +BIN' || { echo "test-native-pkg: BIN/PKG missing" >&2; exit 1; }
    printf '%s\n' "$listing" | grep -Eq '^    PKG +DIR' || { echo "test-native-pkg: USR/PKG missing" >&2; exit 1; }
    printf '%s\n' "$listing" | grep -Eq '^        SEQ +BIN' || { echo "test-native-pkg: USR/PKG/FILES/SEQ missing" >&2; exit 1; }
    printf '%s\n' "$listing" | grep -Eq '^        BAD +BIN' || { echo "test-native-pkg: USR/PKG/FILES/BAD missing" >&2; exit 1; }
    printf '%s\n' "$listing" | grep -Eq '^      INDEX\.TXT +TXT' || { echo "test-native-pkg: USR/PKG/INDEX.TXT missing" >&2; exit 1; }
    printf '%s\n' "$listing" | grep -Eq '^    TESTPKG\.SH +TXT' || { echo "test-native-pkg: TMP/TESTPKG.SH missing" >&2; exit 1; }
    printf '%s\n' "$listing" | grep -Eq '^    SEQ +BIN' && { echo "test-native-pkg: pre-existing BIN/SEQ still present" >&2; exit 1; } || true
    [[ $WORK == "$ROOT/build/emu/"* ]] || { echo "test-native-pkg: WORK outside build/emu: $WORK" >&2; exit 1; }
    echo "test-native-pkg: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

# 5. Full run.
[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
run_one() { # tag emu-run-args...
    local tag=$1
    shift
    "$@" >/dev/null
    "$A2SCREEN" "$tag/snap.png" | tee "$tag/screen80.txt"
    ! grep -Fq 'FAIL' "$tag/screen80.txt"
    grep -Fq 'Installed seq 1.0' "$tag/screen80.txt"
    grep -Eqx '1[ ]*' "$tag/screen80.txt"
    grep -Eqx '2[ ]*' "$tag/screen80.txt"
    grep -Eqx '3[ ]*' "$tag/screen80.txt"
    grep -Fq 'checksum mismatch for badpkg' "$tag/screen80.txt"
    grep -Fq 'sh: command not found' "$tag/screen80.txt"
}
run_one "$WORK/run" "${mame_cmd[@]}"
echo "test-native-pkg: PASS (list/info/install/remove + checksum rejection)"
