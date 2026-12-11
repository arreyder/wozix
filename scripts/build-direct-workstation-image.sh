#!/usr/bin/env bash
# build-direct-workstation-image.sh [--out FILE] [--cmdline TEXT] -- A2-882:
# the ProDOS-free maux workstation card, 16 MiB of Minix v2:
#   a2boot and the direct kernel (build-direct-minix-image.sh)
#   /bin   the patched maux release tools, then the 83 lab tools of the
#          playground card and the classic //e tools over them
#   /etc   rc, rc.conf, motd, passwd, group, hosts, inetd.conf
#   /usr   the release manual pages
# It boots to /bin/msh. Needs os/maux/build.sh patched to have run.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT="$ROOT/build/disks/maux-direct-workstation.hdv"
CMDLINE=
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT=$2; shift 2 ;;
        --cmdline) CMDLINE=$2; shift 2 ;;
        *) echo "usage: $0 [--out FILE] [--cmdline TEXT]" >&2; exit 2 ;;
    esac
done
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1
export GOFLAGS="${GOFLAGS:--buildvcs=false}"

# the playground card's tool set is the one list of "all the tools"
TOOLS=$(sed -n 's/^TOOLS="\(.*\)"$/\1/p' scripts/build-playground-card.sh)
[ "$(echo $TOOLS | wc -w)" -ge 83 ] || { echo "no tool list" >&2; exit 1; }
CLASSIC="stty mem peek poke getty who w"
W="$ROOT/build/workstation"
rm -rf "$W"
mkdir -p "$W/tools" "$W/etc" "$ROOT/build/disks"

echo "== $(echo $TOOLS $CLASSIC | wc -w) tools, -j$(stage_jobs) =="
stage_make_tools $TOOLS $CLASSIC >"$W/tools.log" 2>&1 || {
    tail -30 "$W/tools.log"; exit 1; }
for t in $TOOLS $CLASSIC; do
    cp "build/bin/maux-llvm/$t.bin" "$W/tools/$t"
done

# plain text: the lab tools and msh read it as it is
cp etc/passwd etc/group etc/hosts etc/inetd.conf "$W/etc/"
cat >"$W/etc/rc.conf" <<'RC'
VIDMODE=
ENABLE_DMESG=NO
ENABLE_TIMESYNC=NO
TIMESYNC_HOST=
ENABLE_INETD=NO
ENABLE_CROND=NO
ENABLE_NETD=NO
SYSLOG_HOST=
RC
cat >"$W/etc/rc" <<'RC'
# /etc/rc -- direct boot (A2-882). The kernel has reported the hardware; this
# reports what is started, to the screen and to /var/log/dmesg.
ok() { echo "[ OK ] $*"; echo "[ OK ] $*" >>/var/log/dmesg; }
fail() { echo "[FAIL] $*"; echo "[FAIL] $*" >>/var/log/dmesg; }
rm -rf /tmp/* /var/run/*
ok "Cleared /tmp and /var/run"
if service boot; then ok "Services (/etc/rc.conf)"; else fail "Services"; fi
motd
RC
cat >"$W/etc/motd" <<'MOTD'

maux on Minix v2, booted directly: no ProDOS.
TAB completes commands and file names. "ls /bin" lists the tools.
"dmesg" shows the boot log; "bye" reboots.

MOTD
# motd is also read with cat: maux text (high bit, CR) shows right both ways
python3 -I - "$W/etc/motd" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
open(sys.argv[1], 'wb').write(bytes(0x8D if c == 10 else c | 0x80 for c in data))
PY

args=(--out "$OUT" --tools "$W/tools" --etc "$W/etc" --usr
      --zones 16384 --inodes 1024 --mkdir /root --mkdir /usr/log
      --mkdir /usr/pkg)
[ -z "$CMDLINE" ] || args+=(--cmdline "$CMDLINE")
scripts/build-direct-minix-image.sh "${args[@]}"
# A2-894: the //e's usual verbs exist as hard links (one inode, two names, so
# nothing drifts and no extra zone is spent): halt -> shutdown, reboot -> bye.
A2M="$ROOT/build/tools/a2minix"
"$A2M" ln "$OUT" /bin/shutdown /bin/halt
"$A2M" ln "$OUT" /bin/bye /bin/reboot
"$A2M" ls -l "$OUT" /bin | grep -E ' (halt|reboot)$'
echo "tools in /bin: $("$A2M" ls "$OUT" /bin | wc -l)"
