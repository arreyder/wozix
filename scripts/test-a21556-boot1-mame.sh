#!/usr/bin/env bash
# A2-1556 extended Drive-4 boot-1 qualification for the unified userland fold
# (A2-1546 help/netstat + A2-1550 a2mux + A2-1553 mshwrap clamp + A2-1552
# tooling): one `-nothrottle` headless-MAME boot in the scoped container
# a2-1556-boot1 that runs
#
#   stage 1  scripts/drive4-boot1.msh with its final `bye` stripped (host-side
#            sed => /root/a21556-boot1.msh): the full boot-1 regression
#            (ramtest, ed, uname, df, mount, VFS, lsx, top, lsslot, inetd,
#            0045 PTY relay probes, mshwrap layout, crtblank, rc.conf)
#   stage 2-4 scripts/a21556-foldmux.msh: netstat -h/--help/-s (W5100
#            summary), a2mux -h/--help, the pre-session snapshot, a
#            pipe-driven 2-window a2mux session (which frees the console:
#            the window PTYs are sleep-paced on the guest side), the
#            post-session leak snapshot, and `bye`.  Only its name is typed
#            at the console, so the schedule cannot race the guest.
#
# Scoring is host-side from the run's disk copy: clean boot, release stamp,
# the boot-1 rc set, netstat/a2mux help text, session markers + rc, pipes/oft
# and msh-count equality before/after (0 leaked children/PTYs/pipes), clean
# bye (a2minix fsck) and 0 leftover containers.  No /dev/ttyUSB0, no pushes.
#
#   scripts/test-a21556-boot1-mame.sh [--card IMG] [--stamp HEX] [--frames N]
#                                     [--secs N] [--stage-only] [--check-only DIR]
#
# --card defaults to build/disks/a2-1556-ws.hdv (the head-stamped fold card);
# --stamp is the committed head SHA the card's /etc/wozix-release must carry.
# --stage-only stages the card + guest scripts and prints (0 MAME
# invocations); --check-only re-scores a retained $OUT/run at 0 MAME boots.
# The default runs exactly one boot in a2-1556-boot1.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
export PYTHONDONTWRITEBYTECODE=1

IMG="${A21556_CARD:-$ROOT/build/disks/a2-1556-ws.hdv}"
OUT="$ROOT/build/a2-1556-boot1"
FRAMES="${A21556_FRAMES:-80000}"
SECS="${A21556_SECS:-600}"
STAMP="${A21556_STAMP:-}"
STAGE_ONLY=0
CHECK_ONLY=""
while [ $# -gt 0 ]; do
    case "$1" in
        --card) IMG=$2; shift 2 ;;
        --stamp) STAMP=$2; shift 2 ;;
        --frames) FRAMES=$2; shift 2 ;;
        --secs) SECS=$2; shift 2 ;;
        --stage-only) STAGE_ONLY=1; shift ;;
        --check-only) CHECK_ONLY=$2; shift 2 ;;
        *) echo "usage: $0 [--card IMG] [--stamp HEX] [--frames N] [--secs N] [--stage-only] [--check-only DIR]" >&2; exit 2 ;;
    esac
done
if [ -n "$STAMP" ] && [ ${#STAMP} -gt 8 ]; then
    echo "note: --stamp '$STAMP' exceeds the guest's 8-hex form; using '${STAMP:0:8}'"
    STAMP=${STAMP:0:8}
fi
if [ -n "$CHECK_ONLY" ]; then
    OUT=$(cd "$CHECK_ONLY" && pwd)
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21556-boot1-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21556-boot1-mame: no card $IMG (build it first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
if [ ! -x "$A2M" ]; then
    mkdir -p "$ROOT/build/tools" "$ROOT/build/tmp"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" GOCACHE="$ROOT/build/gocache" \
        TMPDIR="$ROOT/build/tmp" go build -buildvcs=false -o "$A2M" ./cmd/a2minix ) >/dev/null 2>&1 ||
        { echo "test-a21556-boot1-mame: no a2minix" >&2; exit 1; }
fi
STAGE1="$OUT/a21556-boot1.msh"
if [ -z "$CHECK_ONLY" ]; then
    # Stage 1 is the folded drive4-boot1.msh with only its final `bye` removed,
    # so the console is at msh$ when the regression finishes and stages 2-4
    # can run in the same boot; the host file is kept for the byte check.
    sed '/^bye$/d' scripts/drive4-boot1.msh >"$STAGE1" || { echo "stage1 sed failed" >&2; exit 1; }
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    "$A2M" put "$CARD" "$STAGE1" /root/a21556-boot1.msh --mode 0755 >/dev/null
    "$A2M" put "$CARD" scripts/a21556-foldmux.msh /root/a21556-foldmux.msh --mode 0755 >/dev/null
    # maux sh script files must be CR-terminated (ProDOS TXT form; LF scripts
    # run together); the repo file stays LF and the staged copy is converted.
    tr '\n' '\r' <scripts/a21556-mux.sh >"$OUT/a21556-mux.sh"
    "$A2M" put "$CARD" "$OUT/a21556-mux.sh" /root/a21556-mux.sh --mode 0755 >/dev/null
    "$A2M" cat "$CARD" /root/a21556-boot1.msh >"$OUT/staged-boot1.msh" 2>/dev/null || { echo "staged stage1 unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged-boot1.msh" "$STAGE1" || { echo "staged stage1 differs" >&2; exit 1; }
    "$A2M" cat "$CARD" /root/a21556-foldmux.msh >"$OUT/staged-foldmux.msh" 2>/dev/null || { echo "staged foldmux unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged-foldmux.msh" scripts/a21556-foldmux.msh || { echo "staged foldmux differs" >&2; exit 1; }
    "$A2M" cat "$CARD" /root/a21556-mux.sh >"$OUT/staged-mux.sh" 2>/dev/null || { echo "staged mux unreadable" >&2; exit 1; }
    cmp -s "$OUT/staged-mux.sh" "$OUT/a21556-mux.sh" || { echo "staged mux differs" >&2; exit 1; }
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    echo "stage1: drive4-boot1.msh minus the final bye ($(stat -c %s "$STAGE1") B)"
fi
if ((STAGE_ONLY)); then
    echo "test-a21556-boot1-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
EMU_CONTAINERS="a2-1556-boot1"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    # MAME ROMs live outside the worktree; copy them under $OUT so MAME_ROMPATH
    # is repo-relative (the only form the container can see).
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21556-boot1-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    FONT=$(ls "$OUT"/roms/mame/apple2ee/*.chr | head -1)
    [ -n "$FONT" ] || { echo "test-a21556-boot1-mame: no video font" >&2; exit 1; }
    mkdir -p "$OUT/tools"
    ( cd "$ROOT" && GOFLAGS="${GOFLAGS:--buildvcs=false}" go build -o "$OUT/tools/a2screen" ./cmd/a2screen ) 2>"$OUT/a2screen.build.log" ||
        { echo "test-a21556-boot1-mame: a2screen build failed" >&2; exit 1; }
    A2SCREEN="$OUT/tools/a2screen"
    # One scheduled key feed (fields mode): boot -> stage 1 -> stage 2 ->
    # a2mux session -> stage 4 -> final bye.  {w:N} = wait N frames after the
    # previous chunk was typed; {k:ctrl-a} = the a2mux prefix as one press.
    # `a2mux; echo RC=$? > file` is one console line: msh holds the suffix in
    # its buffer, so the rc capture cannot race the session's typed keys.
    # One scheduled key feed: boot -> stage 1 -> the combined fold+mux script.
    # Nothing after the second line is typed: that script paces itself (and
    # `bye`), so a slow stage 1 or fold only delays one queued line.
    KEYS=$'\r\rmsh /root/a21556-boot1.msh\r{w:16000}msh /root/a21556-foldmux.msh\r'
    RUN="$OUT/run"
    rm -rf "$RUN"
    trap 'emu_container_cleanup' EXIT INT TERM
    scripts/emu-run.sh -n a2-1556-boot1 -i "$CARD" -o "$RUN" -p target -d apple2ee \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_LIVE=1 \
        -e "A2_KEYS=$KEYS" >"$OUT/emu.log" 2>&1 &
    EMU_PID=$!
    i=0
    while [ ! -d "$RUN/cfg" ] && kill -0 "$EMU_PID" 2>/dev/null; do
        sleep 0.1; i=$((i + 1)); [ "$i" -gt 900 ] && break
    done
    mkdir -p "$RUN/ctl" "$RUN/snaps"
    : >"$OUT/transcript.txt"
    start=$(date +%s); n=0
    while kill -0 "$EMU_PID" 2>/dev/null; do
        now=$(date +%s); [ $((now - start)) -gt 300 ] && break
        touch "$RUN/ctl/snap"
        i=0
        while [ ! -f "$RUN/ctl/snap.done" ] && [ "$i" -lt 400 ]; do sleep 0.05; i=$((i + 1)); done
        [ -f "$RUN/ctl/snap.done" ] || continue
        rm -f "$RUN/ctl/snap.done"
        for png in $(ls -t "$RUN"/*.png 2>/dev/null || true); do
            n=$((n + 1))
            mv "$png" "$RUN/snaps/$(printf '%05d' "$n").png"
            "$A2SCREEN" -font "$FONT" "$RUN/snaps/$(printf '%05d' "$n").png" >>"$OUT/transcript.txt" 2>/dev/null || true
        done
    done
    touch "$RUN/ctl/exit" 2>/dev/null || true
    wait "$EMU_PID" 2>/dev/null || true
    echo "emu-run done (captures=$n, $(($(date +%s) - start))s real)"
    DISK="$RUN/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21556-boot1-mame: no run disk (see $OUT/emu.log)" >&2; exit 1; }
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
    grep -E 'msh\$|A2BOOT1|A21556|a2mux|W0-|W1-|System halted' "$OUT/run/screen.txt" | head -12 >>"$SC" || true
fi

# --- clean boot + stage sentinels -------------------------------------------
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a2boot1-done | grep -q 'A2BOOT1-DONE'
check $? "stage 1 (boot-1 regression) reached A2BOOT1-DONE (sentinel)"
guest_text /root/a2boot1-byebye | grep -q 'A2BOOT1-BYEBYE'
check $? "stage 1 reached the A2BOOT1-BYEBYE sentinel"
guest_text /root/a2boot1-end | grep -q 'A2BOOT1-END'
check $? "stage 1 finished A2BOOT1-END (bye deferred to the console)"
guest_text /root/a21556-fold-done | grep -q 'A21556-FOLD-DONE'
check $? "stage 2 (fold checks) reached A21556-FOLD-DONE (sentinel)"
guest_text /root/a21556-after-done | grep -q 'A21556-AFTER-DONE'
check $? "stage 4 (after state) reached A21556-AFTER-DONE (sentinel)"
guest_text /root/a21556-alldone | grep -q 'A21556-ALLDONE'
check $? "the combined script reached the bye step (A21556-ALLDONE sentinel)"

# --- stage 1: boot-1 rc set (same contract as the folded template) ----------
s="$(guest_text /root/a2boot1-s)"
echo "== stage 1 rc: $(echo "$s" | tr '\n' ' ')" >>"$SC"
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

# --- stage 2/3/4: folded features -------------------------------------------
f="$(guest_text /root/a21556-s)"
echo "== fold/post rc: $(echo "$f" | tr '\n' ' ')" >>"$SC"
frc_of() { echo "$f" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
[ "$(frc_of NH)" = 0 ] && guest_text /root/a21556-nh | grep -q 'usage: netstat'
check $? "netstat -h (rc=0, usage) [NH=$(frc_of NH)]"
[ "$(frc_of NHH)" = 0 ] && guest_text /root/a21556-nhh | grep -q 'usage: netstat'
check $? "netstat --help (rc=0, usage) [NHH=$(frc_of NHH)]"
[ "$(frc_of NSS)" = 0 ] && guest_text /root/a21556-nss | grep -q 'W5100 chip sockets'
check $? "netstat -s (rc=0, W5100 chip summary section) [NSS=$(frc_of NSS)]"
[ "$(frc_of NB)" = 0 ] && guest_text /root/a21556-nsb | grep -qE 'W5100 chip sockets|Local IPC'
check $? "netstat (rc=0, chip summary + local IPC) [NB=$(frc_of NB)]"
[ "$(frc_of MH)" = 0 ] && guest_text /root/a21556-mh | grep -q 'usage: a2mux'
check $? "a2mux -h (rc=0, usage) [MH=$(frc_of MH)]"
[ "$(frc_of MHH)" = 0 ] && guest_text /root/a21556-mhh | grep -q 'usage: a2mux'
check $? "a2mux --help (rc=0, usage) [MHH=$(frc_of MHH)]"
guest_text /root/w0 | grep -q '^W0-MUX-OK$'
check $? "a2mux window 0 created (W0-MUX-OK on disk)"
guest_text /root/w1r | grep -q '^W1-READY$'
check $? "a2mux ^A c window 1's shell ran a command (W1-READY on disk)"
if [ -n "$STAMP" ]; then
    guest_text /root/w1u | grep -q 'Wozix' && guest_text /root/w1u | grep -q "$STAMP"
else
    guest_text /root/w1u | grep -q 'Wozix'
fi
check $? "a2mux ^A c window 1 ran uname -a (release stamp on disk)"
guest_text /root/w0b | grep -q '^W0-BACK$'
check $? "a2mux ^A 0 switched back to window 0 (W0-BACK on disk)"
guest_text /root/w1b | grep -q '^W1-BACK$'
check $? "a2mux ^A n switched to window 1 (W1-BACK on disk)"
guest_text /root/a21556-mux-rc | grep -q '^A21556-MUX-RC=0$'
check $? "a2mux exited 0 after both windows closed [mux-rc=$(guest_text /root/a21556-mux-rc | head -1)]"
[ "$(frc_of PB)" = 0 ] && [ "$(frc_of PA)" = 0 ] && [ "$(frc_of VB)" = 0 ] && [ "$(frc_of VA)" = 0 ] \
    && [ "$(frc_of TB)" = 0 ] && [ "$(frc_of TA)" = 0 ]
check $? "ps/vmstat/top before+after rc=0 [PB=$(frc_of PB) PA=$(frc_of PA) VB=$(frc_of VB) VA=$(frc_of VA) TB=$(frc_of TB) TA=$(frc_of TA)]"
if guest_text /root/a21556-psa | grep -q 'a2mux'; then
    check 1 "ps after the session has no a2mux process"
else
    check 0 "ps after the session has no a2mux process"
fi
nb=$(guest_text /root/a21556-psb | grep -c 'msh')
na=$(guest_text /root/a21556-psa | grep -c 'msh')
[ "$na" = "$nb" ]
check $? "ps msh count unchanged by the session (before=$nb after=$na)"
pb=$(guest_text /root/a21556-nsb | grep -o 'active pipes: [0-9]* / [0-9]*' | head -1)
pa=$(guest_text /root/a21556-nsa | grep -o 'active pipes: [0-9]* / [0-9]*' | head -1)
ob=$(guest_text /root/a21556-nsb | grep -o 'open files:   [0-9]* / [0-9]*' | head -1)
oa=$(guest_text /root/a21556-nsa | grep -o 'open files:   [0-9]* / [0-9]*' | head -1)
[ -n "$pb" ] && [ "$pb" = "$pa" ] && [ -n "$ob" ] && [ "$ob" = "$oa" ]
check $? "PTY/pipes + open files identical before/after ('$pb' vs '$pa'; '$ob' vs '$oa')"
vb=$(guest_text /root/a21556-vmb | grep -c .)
va=$(guest_text /root/a21556-vma | grep -c .)
[ "$va" -ge 2 ] && [ "$va" = "$vb" ]
check $? "vmstat before/after both have the header + data row (before=$vb after=$va)"
guest_text /root/a21556-tpa | grep -q '0 zmb'
check $? "top after the session: 0 zombie processes"
dump netstat-s /root/a21556-nss 260
dump a2mux-h /root/a21556-mh 200
dump w1r /root/w1r 40
dump mux-rc /root/a21556-mux-rc 60
dump psa /root/a21556-psa 200
dump nsa /root/a21556-nsa 240

# --- clean end + fsck + containers -------------------------------------------
"$A2M" fsck "$DISK" >"$OUT/a2minix-fsck.log" 2>&1
frc=$?
fout=$(cat "$OUT/a2minix-fsck.log")
if [ $frc = 0 ]; then
    check 0 "a2minix fsck clean after the run"
elif printf '%s' "$fout" | grep -q 'found 1 problem' && printf '%s' "$fout" | grep -q 's_state=0'; then
    check 0 "a2minix fsck: only the honest mounted-volume state after bye"
else
    check 1 "a2minix fsck state" "(see $OUT/a2minix-fsck.log)"
fi
cat "$OUT/a2minix-fsck.log" >>"$SC"
emu_container_cleanup
left=$(docker ps -a --filter name=a2-1556-boot1 --format '{{.Names}}' | wc -l)
check "$([ "$left" = 0 ] && echo 0 || echo 1)" "0 leftover a2-1556-boot1 containers" "(left=$left)"
echo "== leftover a2-1556-boot1 containers: $left ==" >>"$SC"
echo "== checks: $FAILED failed ==" >>"$SC"
cat "$SC"
if [ "$FAILED" = 0 ]; then echo "test-a21556-boot1-mame: PASS (${CHECK_ONLY:+re-scored at 0 MAME boots})"; exit 0; fi
echo "test-a21556-boot1-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1
