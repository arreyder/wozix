#!/usr/bin/env bash
# M6/A2-539 service-manager qualification runner. Mirror of scripts/test-maux-logging.sh.
#
#   scripts/test-maux-service.sh --stage-only
#       HOST-only preflight: run the gcc host test for the pure rc.conf core,
#       build service.bin, stage it as BIN/SERVICE plus ETC/RC.CONF + ETC/RC.BSD
#       on a disposable copy of build/disks/maux-unix.po in
#       $ROOT/build/emu/a2-service.XXXXXX, verify acx export --raw byte-exact,
#       print the MAME command, exit 0 with 0 MAME invocations.
#
#   scripts/test-maux-service.sh
#       Full run (needs the MAME reservation): boot the staged disk and run
#       `service list` / `service boot`.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

export GOFLAGS="${GOFLAGS:--buildvcs=false}"

ACX="$ROOT/toolchains/.install/bin/acx"
A2DISK="$ROOT/build/tools/a2disk"
A2SCREEN="$ROOT/build/tools/a2screen"
SVC_BIN="$ROOT/build/bin/maux-llvm/service.bin"
CONF="$ROOT/etc/rc.conf"
RCBSD="$ROOT/etc/rc.bsd"

MAUX_UNIX_DISK=${MAUX_UNIX_DISK:-}
if [[ -z $MAUX_UNIX_DISK ]]; then
    for c in "$ROOT/build/disks/maux-unix.po" \
             "$(dirname "$ROOT")/wozix/build/disks/maux-unix.po"; do
        [[ -f $c ]] && { MAUX_UNIX_DISK=$c; break; }
    done
fi
[[ -f ${MAUX_UNIX_DISK:-} ]] || { echo "test-maux-service: no maux-unix.po (set MAUX_UNIX_DISK)" >&2; exit 1; }

STAGE_ONLY=0
EMU=0
for arg in "$@"; do
    case "$arg" in
        --stage-only) STAGE_ONLY=1 ;;
        --emu) EMU=1 ;;
        -h|--help) sed -n '2,16p' "$0"; exit 0 ;;
        *) echo "test-maux-service: unknown argument '$arg'" >&2; exit 2 ;;
    esac
done

sha() { sha256sum "$1" | cut -d' ' -f1; }

echo "== service host test (gcc -std=c99 -Wall -Wextra -Werror) =="
mkdir -p "$ROOT/build"
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$ROOT/build/service_host_test" \
    "$ROOT/apps/maux/service_host_test.c"
# Host-bound parser units (A2-615 NIT 2): the same test built with
# -DSERVICE_HOST, run without a service binary so only the parser checks
# execute (target-bound units live in the binary above; the two sets are
# mutually exclusive per binary).
gcc -std=c99 -Wall -Wextra -Werror -O2 -DSERVICE_HOST \
    -o "$ROOT/build/service_host_test_host" \
    "$ROOT/apps/maux/service_host_test.c"
# Host service binary: shared spawn launch path + test hook (never in maux).
gcc -std=c99 -Wall -Wextra -Werror -O2 -DSERVICE_HOST -DSERVICE_TEST_HOOK \
    -o "$ROOT/build/service" "$ROOT/apps/maux/service.c"
"$ROOT/build/service_host_test" "$ROOT/build/service" || { echo "test-maux-service: host test failed" >&2; exit 1; }
"$ROOT/build/service_host_test_host" || { echo "test-maux-service: host-bound parser test failed" >&2; exit 1; }

echo "== cron host test (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$ROOT/build/cron_host_test" \
    "$ROOT/apps/maux/cron_host_test.c"
"$ROOT/build/cron_host_test" || { echo "test-maux-service: cron host test failed" >&2; exit 1; }

echo "== enable/disable round trip (host service binary, temp rc.conf) =="
FIXTURE="$ROOT/build/svc-enable-test.conf"
printf '# fixture\nVIDMODE=80\nENABLE_INETD=NO\n' > "$FIXTURE"
"$ROOT/build/service" -f "$FIXTURE" crond enable >/dev/null || { echo "test-maux-service: enable failed" >&2; exit 1; }
grep -q '^ENABLE_CROND=YES$' "$FIXTURE" || { echo "test-maux-service: ENABLE_CROND=YES missing" >&2; exit 1; }
"$ROOT/build/service" -f "$FIXTURE" crond disable >/dev/null || { echo "test-maux-service: disable failed" >&2; exit 1; }
grep -q '^ENABLE_CROND=NO$' "$FIXTURE" || { echo "test-maux-service: ENABLE_CROND=NO missing" >&2; exit 1; }
grep -q '^ENABLE_INETD=NO$' "$FIXTURE" || { echo "test-maux-service: neighbour key disturbed" >&2; exit 1; }
"$ROOT/build/service" -f "$FIXTURE" list | grep -q 'crond *disabled' || { echo "test-maux-service: crond not listed as disabled" >&2; exit 1; }
rm -f "$FIXTURE"

CROND_BIN="$ROOT/build/bin/maux-llvm/crond.bin"
CRONTAB_BIN="$ROOT/build/bin/maux-llvm/crontab.bin"
make "$SVC_BIN" "$CROND_BIN" "$CRONTAB_BIN" "$A2DISK" >/dev/null
[[ -f $SVC_BIN ]] || { echo "test-maux-service: $SVC_BIN missing" >&2; exit 1; }
[[ -f $CROND_BIN ]] || { echo "test-maux-service: $CROND_BIN missing" >&2; exit 1; }
[[ -f $CRONTAB_BIN ]] || { echo "test-maux-service: $CRONTAB_BIN missing" >&2; exit 1; }
echo "== target builds (LLVM-MOS, maux-llvm pattern rule) =="
for b in "$SVC_BIN:service" "$CROND_BIN:crond" "$CRONTAB_BIN:crontab"; do
    bin=${b%%:*}; name=${b##*:}
    end=$(grep -E '__bss_end' "${bin%.bin}.map" | awk '{print $1}')
    printf '  %s.bin: %s B, image end $%s\n' "$name" "$(stat -c %s "$bin")" "$end"
done

mkdir -p "$ROOT/build/emu"
WORK=$(mktemp -d "$ROOT/build/emu/a2-service.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT INT TERM
DISK="$WORK/service.po"
cp "$MAUX_UNIX_DISK" "$DISK"
"$ACX" mkdir -d "$DISK" ETC >/dev/null 2>&1 || true
"$ACX" import -f -d "$DISK" --raw -t BIN -a 0x0800 --dir=BIN -n SERVICE "$SVC_BIN" >/dev/null
"$ACX" import -f -d "$DISK" --raw -t TXT --dir=ETC -n RC.CONF "$CONF" >/dev/null
"$ACX" import -f -d "$DISK" --raw -t TXT --dir=ETC -n RC.BSD "$RCBSD" >/dev/null
"$A2DISK" normalize "$DISK"

echo "== staged files =="
listing=$("$ACX" list -r -d "$DISK")
printf '%s\n' "$listing" | grep -Eq '^    SERVICE +BIN' || { echo "test-maux-service: BIN/SERVICE missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -Eq '^    RC.CONF +TXT' || { echo "test-maux-service: ETC/RC.CONF missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -Eq '^    RC.BSD +TXT' || { echo "test-maux-service: ETC/RC.BSD missing" >&2; exit 1; }
printf '%s\n' "$listing" | grep -E 'SERVICE|RC\.'
echo "== byte-exact import/export check =="
for pair in "BIN/SERVICE:$SVC_BIN" "ETC/RC.CONF:$CONF" "ETC/RC.BSD:$RCBSD"; do
    path=${pair%%:*}; src=${pair#*:}
    out=$(printf '%s' "$path" | tr '/' '_')
    "$ACX" export --raw -d "$DISK" -o "$WORK/$out" "$path"
    a=$(sha "$src"); b=$(sha "$WORK/$out")
    printf '%-13s import=%s export=%s\n' "$path" "$a" "$b"
    [[ "$a" == "$b" ]] || { echo "test-maux-service: $path byte mismatch" >&2; exit 1; }
done

mame_cmd=( scripts/emu-run.sh -i "$DISK" -o "$WORK/run" -p target -f 3600 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2400 \
    -k $'service list\rservice boot\r' )
echo "== MAME 0.285 command (staged disk $DISK) =="
printf '  %s\n' "${mame_cmd[*]}"

if ((STAGE_ONLY || !EMU)); then
    echo "test-maux-service: HOST-only PASS (0 MAME invocations; pass --emu for the boot)"
    exit 0
fi

[[ -x $A2SCREEN ]] || make "$A2SCREEN" >/dev/null
"${mame_cmd[@]}" >/dev/null
"$A2SCREEN" "$WORK/run/snap.png" | tee "$WORK/run/screen80.txt"
grep -Eq 'inetd +disabled' "$WORK/run/screen80.txt" || { echo "test-maux-service: no list output" >&2; exit 1; }
echo "test-maux-service: PASS"
