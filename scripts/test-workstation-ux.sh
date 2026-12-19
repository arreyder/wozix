#!/usr/bin/env bash
# M6 workstation UX qualification runner (apps/maux/motd.c + apps/maux/sysmon.c).
# Mirror of scripts/test-native-pkg.sh.
#
#   scripts/test-workstation-ux.sh --stage-only
#       HOST-only preflight: build BIN/MOTD (motd.bin) + BIN/SYSMON
#       (sysmon.bin) and a short ETC/MOTD fixture on a disposable copy of
#       build/disks/maux-unix.po in $ROOT/build/emu/a2-ux.XXXXXX -- verify
#       both binaries export byte-exactly, print the MAME command, and exit 0
#       WITHOUT starting Docker/MAME.
#
#   scripts/test-workstation-ux.sh
#       Full run (needs the MAME reservation): boot the staged disk and run
#       `vidmode 80`, `motd`, and `sysmon -n 2`, checking the MOTD text and
#       the SYSMON dashboard + DONE-free clean exit on the decoded screen.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# git worktrees nested in the hg-managed repos root confuse Go's VCS
# stamping (go build fails with "multiple VCS detected"); the tools built
# here need no stamping, so default it off (explicit GOFLAGS still wins).
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
MOTD_BIN="$ROOT/build/bin/maux-llvm/motd.bin"
SYSMON_BIN="$ROOT/build/bin/maux-llvm/sysmon.bin"

MAUX_UNIX_DISK=${MAUX_UNIX_DISK:-}
if [[ -z $MAUX_UNIX_DISK ]]; then
    for c in "$ROOT/build/disks/maux-unix.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-unix.po"; do
        [[ -f $c ]] && { MAUX_UNIX_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_UNIX_DISK:-} ]] || { echo "test-workstation-ux: no maux-unix.po (set MAUX_UNIX_DISK)" >&2; exit 1; }

STAGE_ONLY=0
EMU=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "test-workstation-ux: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

# 1. Build both guest binaries and the disk tool.
mkdir -p "$ROOT/build"
make "$MOTD_BIN" "$SYSMON_BIN" "$A2DISK" >/dev/null
[[ -f $MOTD_BIN && -f $SYSMON_BIN && -x $A2DISK ]] || {
    echo "test-workstation-ux: motd/sysmon/a2disk artifacts missing" >&2; exit 1; }

# 2. Stage a disposable disk under build/emu (inside Docker's -v "$ROOT:/work").
mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-ux.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/ux.po"
cp "$MAUX_UNIX_DISK" "$DISK"

# /etc/motd fixture (the guest motd prints this verbatim when present).
printf 'Wozix lab workstation\nuse sysmon to watch the machine\n' >"$WORK/motd.txt"

"$ACX" mkdir -d "$DISK" ETC >/dev/null 2>&1 || true
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n MOTD "$MOTD_BIN" >/dev/null
"$ACX" import -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n SYSMON "$SYSMON_BIN" >/dev/null
"$ACX" import -d "$DISK" --raw -t TXT --dir=ETC -n MOTD "$WORK/motd.txt" >/dev/null
"$A2DISK" normalize "$DISK"

# 3. Directory listing + byte-exact export of both binaries and the MOTD text.
echo "== staged workstation files =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -E 'MOTD|SYSMON' || true
echo "== byte-exact import/export check =="
for pair in "BIN/MOTD:$MOTD_BIN" "BIN/SYSMON:$SYSMON_BIN" "ETC/MOTD:$WORK/motd.txt"; do
    path=${pair%%:*}
    src=${pair#*:}
    outname=$(printf '%s' "$path" | tr '/' '_')
    "$ACX" export --raw -d "$DISK" -o "$WORK/$outname" "$path"
    a=$(sha "$src")
    b=$(sha "$WORK/$outname")
    printf '%-11s import=%s export=%s\n' "$path" "$a" "$b"
    [[ "$a" == "$b" ]] || { echo "test-workstation-ux: $path byte mismatch" >&2; exit 1; }
done

# 4. The MAME command Agent 2 would run (printed always; executed only in full mode).
mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -f 9000 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=7500 \
    -k $'vidmode 80\rmotd\rsysmon -n 2\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    # acx list -r prints name-only rows; BIN/MOTD is `^    MOTD +BIN`,
    # ETC/MOTD is the 6-space `      MOTD +TXT` row (never BIN).
    printf '%s\n' "$listing" | grep -Eq '^    MOTD +BIN' || { echo "test-workstation-ux: BIN/MOTD missing" >&2; exit 1; }
    printf '%s\n' "$listing" | grep -Eq '^    SYSMON +BIN' || { echo "test-workstation-ux: BIN/SYSMON missing" >&2; exit 1; }
    # ETC/MOTD sits at depth 2 like BIN/* (`^    MOTD TXT`, type distinguishes it).
    printf '%s\n' "$listing" | grep -Eq '^    MOTD +TXT' || { echo "test-workstation-ux: ETC/MOTD missing" >&2; exit 1; }
    [[ $WORK == "$ROOT/build/emu/"* ]] || { echo "test-workstation-ux: WORK outside build/emu: $WORK" >&2; exit 1; }
    echo "test-workstation-ux: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

# 5. Full run.
[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -Fq 'Wozix lab workstation' "$WORK/run/screen80.txt"
grep -Eq 'CPU +\[#*-+\]' "$WORK/run/screen80.txt"
grep -Fq 'UPTIME' "$WORK/run/screen80.txt"
echo "test-workstation-ux: PASS (vidmode/motd/sysmon -n 2)"
