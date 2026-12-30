#!/usr/bin/env bash
# Drive-4 boot 1 smoke template (generalized from A2-1547's
# test-a21547-boot1-mame.sh): an independent `-nothrottle` headless-MAME
# smoke of a Drive-4 candidate card on the deterministic workstation card.
#
# Boots the card with no CoGS card (the MAME `target` profile has slot 6
# empty), runs scripts/drive4-boot1.msh at msh$ (ramtest, ed, msh, VFS, df,
# mount, mshwrap/crtblank, top, lsslot, an inetd parse/listen smoke, the
# 0045 PTY relay probes) and verifies clean boot, release stamp, clean bye,
# host-side fsck and 0 leftovers.  Guest text is maux text (bit 7), so
# results are written under /root and decoded from the run's disk copy.
#
#   scripts/test-drive4-boot1-mame.sh [--card IMG] [--stamp HEX] [--frames N]
#                                     [--container NAME]
#                                     [--stage-only] [--check-only DIR]
#
# CB-11 (A2-1582): the romset comes from scripts/lib/emu-roms.sh (a fresh
# worktree's old `$(dirname "$ROOT")` fallback never resolved the shared
# wozix tree), and the run prints a parseable
# `CARD_SHA256=<sha> SIZE=<bytes> PATH=<path>` line plus `RESULT=`.
#
# --card defaults to build/disks/drive4-ws.hdv; pass the qualified card
# (A2-1547's is build/disks/a2-1547-ws.hdv, `a29c92e3…`).  --stamp HEX makes
# the `uname -a` check require that release stamp (A2-1547's is `8a579a39`);
# without it the check only requires Wozix.  --stage-only stages the card +
# scripts and prints the command (0 MAME invocations); --check-only re-scores
# a retained $OUT at 0 MAME boots.  The default runs exactly one boot in the
# scoped container a2-drive4-boot1.  No /dev/ttyUSB0, no pushes.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
. "$ROOT/scripts/lib/emu-roms.sh"
. "$ROOT/scripts/lib/card-summary.sh"
export PYTHONDONTWRITEBYTECODE=1

IMG="${A2BOOT1_CARD:-$ROOT/build/disks/drive4-ws.hdv}"
OUT="$ROOT/build/drive4-boot1"
CNAME="${A2BOOT1_CONTAINER:-a2-drive4-boot1}"
FRAMES="${A2BOOT1_FRAMES:-16000}"
SECS="${A2BOOT1_SECS:-420}"
STAMP="${A2BOOT1_STAMP:-}"
STAGE_ONLY=0
CHECK_ONLY=""
while [ $# -gt 0 ]; do
    case "$1" in
        --card) IMG=$2; shift 2 ;;
        --stamp) STAMP=$2; shift 2 ;;
        --frames) FRAMES=$2; shift 2 ;;
        --container) CNAME=$2; shift 2 ;;
        --stage-only) STAGE_ONLY=1; shift ;;
        --check-only) CHECK_ONLY=$2; shift 2 ;;
        *) echo "usage: $0 [--card IMG] [--stamp HEX] [--frames N] [--container NAME] [--stage-only] [--check-only DIR]" >&2; exit 2 ;;
    esac
done
if [ -n "$CHECK_ONLY" ]; then
    OUT="$CHECK_ONLY"
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-drive4-boot1-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
    IMG="${IMG:-$OUT/card.hdv}"
fi
[ -f "$IMG" ] || { echo "test-drive4-boot1-mame: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-drive4-boot1-mame: no a2minix" >&2; exit 1; }
fi
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" scripts/drive4-boot1.msh /root/drive4-boot1.msh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/drive4-boot1.msh >"$OUT/staged.msh" || { echo "staged script unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged.msh" scripts/drive4-boot1.msh || { echo "staged script differs" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    card_summary_line "$IMG"
fi
if ((STAGE_ONLY)); then
    echo "test-drive4-boot1-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
EMU_CONTAINERS="$CNAME"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    # MAME ROMs live outside the worktree; copy them under $OUT so MAME_ROMPATH
    # is repo-relative (the only form the container can see).
    ROMSRC=$(a2_mame_roms_require "$ROOT" test-drive4-boot1-mame) || exit 1
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/drive4-boot1.msh\r'
    echo "run:  scripts/emu-run.sh -n $CNAME -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+msh>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CNAME" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-drive4-boot1-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
fi

SC="$OUT/scorecard.txt"
: >"$SC"
FAILED=0
check() { # check <ok> <label> [detail]
    if [ "$1" = 0 ]; then echo "  ok   $2" >>"$SC"; else echo "  FAIL $2 ${3:-}" >>"$SC"; FAILED=$((FAILED + 1)); fi
}
guest_text() {
    "$A2M" cat "$DISK" "$1" 2>/dev/null | python3 -c 'import sys;d=sys.stdin.buffer.read();d=bytes(b&0x7f for b in d).replace(b"\r", b"\n");sys.stdout.write(d.decode("ascii","replace"))'
}
guest_size() { "$A2M" cat "$DISK" "$1" 2>/dev/null | wc -c; }
dump() { # dump <name> <file> [max]
    echo "-- $1:" >>"$SC"
    guest_text "$2" | head -c "${3:-240}" | sed 's/^/   /' >>"$SC"
    echo >>"$SC"
}
echo "== console (informational) ==" >>"$SC"
if [ -f "$OUT/run/screen.txt" ]; then
    grep -E 'msh\$|A2BOOT1|System halted' "$OUT/run/screen.txt" | head -6 >>"$SC" || true
fi
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a2boot1-done | grep -q 'A2BOOT1-DONE'
check $? "guest script reached A2BOOT1-DONE (sentinel)"

s="$(guest_text /root/a2boot1-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
[ "$(rc_of RA)" = 0 ] && guest_text /root/a2boot1-ram | grep -q 'RAMTEST OK'
check $? "ramtest (rc=0, RAMTEST OK) [RA=$(rc_of RA)]"
[ "$(rc_of ED)" = 0 ] && guest_text /root/a2boot1-ed | grep -q 'ED-OK'
check $? "ed -s writes ED-OK (rc=0) [ED=$(rc_of ED)]"
if [ -n "$STAMP" ]; then
    [ "$(rc_of UN)" = 0 ] && guest_text /root/a2boot1-uname | grep -q "$STAMP"
else
    [ "$(rc_of UN)" = 0 ] && guest_text /root/a2boot1-uname | grep -q 'Wozix'
fi
check $? "uname -a (rc=0${STAMP:+, release stamp $STAMP}) [UN=$(rc_of UN)]"
[ "$(rc_of DF)" = 0 ] && [ "$(guest_size /root/a2boot1-df)" -gt 0 ]
check $? "df (rc=0, output) [DF=$(rc_of DF)]"
[ "$(rc_of MN)" = 0 ] && guest_text /root/a2boot1-mount | grep -q '/dev/s7d1 on / type minix2'
check $? "mount lists /dev/s7d1 on / minix2 (rc=0) [MN=$(rc_of MN)]"
[ "$(rc_of VW)" = 0 ] && [ "$(rc_of VR)" = 0 ] && [ "$(rc_of VX)" = 0 ]
check $? "VFS write/read/unlink rc=0 [VW=$(rc_of VW) VR=$(rc_of VR) VX=$(rc_of VX)]"
guest_text /root/a2boot1-vfsread | grep -q '^A2BOOT1-VFS$'
check $? "VFS read-back is byte-identical (A2BOOT1-VFS)"
[ "$(rc_of LS)" = 0 ] && guest_text /root/a2boot1-lsx | grep -qE '(^|[[:space:]])etc($|[[:space:]])'
check $? "lsx / (rc=0, listing) [LS=$(rc_of LS)]"
[ "$(rc_of TP)" = 0 ] && [ "$(guest_size /root/a2boot1-top)" -gt 0 ]
check $? "top -b -c -n 1 (rc=0, output) [TP=$(rc_of TP)]"
[ "$(rc_of SL)" = 0 ] && guest_text /root/a2boot1-lsslot | grep -q 'CPU'
check $? "lsslot (rc=0, CPU line) [SL=$(rc_of SL)]"
if guest_text /root/a2boot1-inetd | grep -q 'has no services'; then
    check 1 "inetd parsed the full conf (no 'has no services')" "[IN=$(rc_of IN)]"
else
    check 0 "inetd parsed the full conf (no 'has no services') [IN=$(rc_of IN)]"
fi
[ "$(guest_size /root/a2boot1-inetd)" -gt 0 ]
check $? "inetd produced a parse/listen diagnostic [IN=$(rc_of IN)]"
[ "$(rc_of E1)" = 0 ] && guest_text /root/a2boot1-etc | grep -q 'motd'
check $? "PTY relay: external lsx /etc prints the listing [E1=$(rc_of E1)]"
[ "$(rc_of E2)" = 0 ] && guest_text /root/a2boot1-red | grep -q '^HI$'
check $? "PTY relay: echo > /tmp + cat readback is HI [E2=$(rc_of E2)]"
[ "$(rc_of E3)" = 0 ] && guest_text /root/a2boot1-pass | grep -q 'motd'
check $? "PTY relay: msh -c 'ls /etc' passthrough prints the listing [E3=$(rc_of E3)]"
[ "$(rc_of WP)" = 0 ] && [ "$(guest_text /root/a2boot1-wrap | grep -c '/bin/msh')" -ge 2 ] && [ "$(guest_text /root/a2boot1-wrap | grep -c '/bin/crtblank')" -ge 1 ]
check $? "mshwrap layout: /bin/msh + /bin/msh.real + /bin/crtblank [WP=$(rc_of WP)]"
[ "$(rc_of CB)" = 0 ] && guest_text /root/a2boot1-crt | grep -qi 'usage:'
check $? "crtblank --help (rc=0, usage) [CB=$(rc_of CB)]"
guest_text /root/a2boot1-rcconf | grep -q '^CRTBLANK_TIMEOUT=300$'
check $? "rc.conf carries CRTBLANK_TIMEOUT=300"
if [ "$(guest_size /root/a2boot1-byebye)" -gt 0 ]; then
    guest_text /root/a2boot1-byebye | grep -q A2BOOT1-BYEBYE
    check $? "smoke reached bye (A2BOOT1-BYEBYE sentinel)"
else
    [ "$(guest_size /root/a2boot1-done)" -gt 0 ] && echo "$s" | grep -q '^BY='
    check $? "smoke reached bye (retained run: done sentinel + BY=$(rc_of BY))"
fi
dump ramtest /root/a2boot1-ram 160
dump ed /root/a2boot1-ed 120
dump uname /root/a2boot1-uname 120
dump df /root/a2boot1-df 160
dump mount /root/a2boot1-mount 120
dump top /root/a2boot1-top 240
dump lsslot /root/a2boot1-lsslot 160
dump inetd /root/a2boot1-inetd 200
dump lsx-etc /root/a2boot1-etc 120
dump red /root/a2boot1-red 80
dump wrap /root/a2boot1-wrap 200
# clean bye: the post-run volume fsck, host-side
"$A2M" fsck "$DISK" >"$OUT/a2minix-fsck.log" 2>&1
frc=$?
fout=$(cat "$OUT/a2minix-fsck.log")
if [ $frc = 0 ]; then
    check 0 "a2minix fsck clean after the smoke"
elif printf '%s' "$fout" | grep -q 'found 1 problem' && printf '%s' "$fout" | grep -q 's_state=0'; then
    check 0 "a2minix fsck: only the honest mounted-volume state after bye"
else
    check 1 "a2minix fsck state" "(see $OUT/a2minix-fsck.log)"
fi
cat "$OUT/a2minix-fsck.log" >>"$SC"
emu_container_cleanup
left=$(docker ps -a --filter name="$CNAME" --format '{{.Names}}' | wc -l)
check "$([ "$left" = 0 ] && echo 0 || echo 1)" "0 leftover $CNAME containers" "(left=$left)"
echo "== leftover $CNAME containers: $left ==" >>"$SC"
echo "== checks: $FAILED failed ==" >>"$SC"
cat "$SC"
card_summary_line "$IMG"
if [ "$FAILED" = 0 ]; then echo "RESULT=PASS"; echo "test-drive4-boot1-mame: PASS"; exit 0; fi
echo "RESULT=FAIL checks=$FAILED"
echo "test-drive4-boot1-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1
