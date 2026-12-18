#!/usr/bin/env bash
# A2-1851 bounded MAME self-smoke: cut, paste and vmstat on the guest image.
# Stages the head builds as /bin/{cut,paste,vmstat} and the base revisions
# (5024c522) as /root/{cut,paste,vmstat}-base, then one scoped -nothrottle
# headless boot in container a2-1851-smoke (0 leftovers).  Scoring is
# host-side from the run disk: cut/paste head vs base byte-identical and
# paste equal to the known pairing, vmstat 3 real rows with sane fields and
# percentages, the new delay/count validation diagnostics, fsck and
# leftover-container checks.
#
#   scripts/test-a21851-tools-mame.sh [--card IMG] [--frames N] [--secs N]
#                                     [--stage-only] [--check-only DIR]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="${A21851_CARD:-$ROOT/build/workstation-test/ws.hdv}"
OUT="$ROOT/build/a21851-smoke"
FRAMES="${A21851_FRAMES:-32000}"
SECS="${A21851_SECS:-600}"
BASE="${A21851_BASE:-5024c522}"
STAGE_ONLY=0
CHECK_ONLY=""
while [ $# -gt 0 ]; do
    case "$1" in
    --card) IMG=$2; shift 2 ;;
    --frames) FRAMES=$2; shift 2 ;;
    --secs) SECS=$2; shift 2 ;;
    --stage-only) STAGE_ONLY=1; shift ;;
    --check-only) CHECK_ONLY=$2; shift 2 ;;
    *) echo "usage: $0 [--card IMG] [--frames N] [--secs N] [--stage-only] [--check-only DIR]" >&2; exit 2 ;;
    esac
done
if [ -n "$CHECK_ONLY" ]; then
    OUT="$CHECK_ONLY"
    [ -f "$OUT/run/disk.hdv" ] || { echo "test-a21851-tools-mame: no $OUT/run/disk.hdv" >&2; exit 1; }
fi
[ -f "$IMG" ] || { echo "test-a21851-tools-mame: no card $IMG (build one first)" >&2; exit 1; }
mkdir -p "$OUT"
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { echo "test-a21851-tools-mame: no a2minix" >&2; exit 1; }
if [ -z "$CHECK_ONLY" ]; then
    CARD="$OUT/card.hdv"
    cp "$IMG" "$CARD"
    for t in cut paste vmstat; do
        mkdir -p "$OUT/base-src"
        git show "$BASE:apps/maux/$t.c" >"$OUT/base-src/$t.c"
        ( cd "$ROOT" && TMPDIR="$ROOT/build/tmp" MAUX_NOSTDIO=1 \
            sdk/maux/bin/mos-maux-clang -Oz -I apps/maux \
            -o "$OUT/$t-base.bin" "$OUT/base-src/$t.c" ) ||
            { echo "test-a21851-tools-mame: base $t build failed" >&2; exit 1; }
        "$A2M" rm "$CARD" "/bin/$t" >/dev/null 2>&1 || true
        # Direct-workstation tools carry their load address in gid ($0800).
        "$A2M" put "$CARD" "build/bin/maux-llvm/$t.bin" "/bin/$t" \
            --mode 0755 --gid 2048 >/dev/null
        "$A2M" put "$CARD" "$OUT/$t-base.bin" "/root/$t-base" \
            --mode 0755 --gid 2048 >/dev/null
        "$A2M" cat "$CARD" "/bin/$t" | cmp -s - "build/bin/maux-llvm/$t.bin" ||
            { echo "staged /bin/$t differs" >&2; exit 1; }
        "$A2M" stat "$CARD" "/bin/$t" | grep -q 'gid: 2048' ||
            { echo "staged /bin/$t lost the \$0800 load address" >&2; exit 1; }
    done
    printf 'a1\nb2\nc3\n' >"$OUT/p1.txt"
    printf 'x\ny\nz\n' >"$OUT/p2.txt"
    "$A2M" put "$CARD" "$OUT/p1.txt" /root/a21851-p1 --mode 0644 >/dev/null
    "$A2M" put "$CARD" "$OUT/p2.txt" /root/a21851-p2 --mode 0644 >/dev/null
    "$A2M" put "$CARD" scripts/a21851-tools.msh /root/a21851-tools.msh --mode 0755 >/dev/null
    echo "card: $(basename "$IMG") $(sha256sum "$IMG" | cut -d' ' -f1) $(stat -c %s "$IMG") B"
    echo "staged card: $(sha256sum "$CARD" | cut -d' ' -f1)"
    for t in cut paste vmstat; do
        echo "$t head: $(sha256sum "build/bin/maux-llvm/$t.bin" | cut -d' ' -f1) $(stat -c %s "build/bin/maux-llvm/$t.bin") B"
        echo "$t base: $(sha256sum "$OUT/$t-base.bin" | cut -d' ' -f1) $(stat -c %s "$OUT/$t-base.bin") B"
    done
fi
if ((STAGE_ONLY)); then
    echo "test-a21851-tools-mame: STAGE OK (0 MAME invocations)"
    exit 0
fi
CONTAINER="a2-1851-smoke"
if [ -n "$CHECK_ONLY" ]; then
    DISK="$OUT/run/disk.hdv"
    echo "== check-only: re-scoring $OUT at 0 MAME boots =="
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a21851-tools-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    KEYS=$'\r\rmsh /root/a21851-tools.msh\r'
    echo "run:  scripts/emu-run.sh -n $CONTAINER -i $CARD -o $OUT/run -p target -f $FRAMES -t $SECS -e A2_CAPS=off -e A2_KEY_DELAY=4000 -e A2_POST_FRAMES=2000 -k <boot+smoke>"
    trap 'emu_container_cleanup' EXIT INT TERM
    rm -rf "$OUT/run"
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    run_rc=$?
    DISK="$OUT/run/disk.hdv"
    [ -f "$DISK" ] || { echo "test-a21851-tools-mame: no run disk (rc=$run_rc, see $OUT/emu.log)" >&2; exit 1; }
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

echo "== console (informational) ==" >>"$SC"
if [ -f "$OUT/run/screen.txt" ]; then
    grep -E 'msh\$|A21851|a21851-' "$OUT/run/screen.txt" | head -8 >>"$SC" || true
fi
guest_text /var/log/dmesg | grep -q 'Starting /bin/msh'
check $? "clean boot: /etc/rc reached Starting /bin/msh (dmesg)"
guest_text /root/a21851-s | grep -q 'A21851-DONE'
check $? "guest script reached A21851-DONE sentinel"
s="$(guest_text /root/a21851-s)"
echo "== guest rc summary: $(echo "$s" | tr '\n' ' ')" >>"$SC"
rc_of() { echo "$s" | sed -n "s/^$1=\([0-9]*\)$/\1/p" | head -1; }
for pair in "CUT:head cut" "CUTB:base cut" "PASTE:head paste" "PASTEB:base paste" "VM:vmstat 1 3" "VMBAD:vmstat invalid delay (expect 2)" "VMZERO:vmstat 1 0 (expect 2)"; do
    k=${pair%%:*}; name=${pair#*:}
    want=0
    case "$k" in VMBAD|VMZERO) want=2 ;; esac
    [ "$(rc_of "$k")" = "$want" ]
    check $? "$name rc=$want [$k=$(rc_of "$k")]"
done
guest_text /root/a21851-cut.log >"$OUT/cut.txt"
guest_text /root/a21851-cut-base.log >"$OUT/cut-base.txt"
guest_text /root/a21851-paste.log >"$OUT/paste.txt"
guest_text /root/a21851-paste-base.log >"$OUT/paste-base.txt"
guest_text /root/a21851-vmstat.log >"$OUT/vmstat.txt"
guest_text /root/a21851-vmstat-bad.log >"$OUT/vmstat-bad.txt"
guest_text /root/a21851-vmstat-zero.log >"$OUT/vmstat-zero.txt"
[ -s "$OUT/cut.txt" ] && cmp -s "$OUT/cut.txt" "$OUT/cut-base.txt"
check $? "cut head == base on /etc/passwd (non-empty)"
cmp -s "$OUT/paste.txt" "$OUT/paste-base.txt"
check $? "paste head == base on the fixture pair"
python3 - "$OUT/paste.txt" <<'PY'
import sys
got = open(sys.argv[1], "r", errors="replace").read()
want = "a1\tx\nb2\ty\nc3\tz\n"
print("paste_exact=" + ("1" if got == want else "0"))
sys.exit(0 if got == want else 1)
PY
check $? "paste pairing is a1<TAB>x / b2<TAB>y / c3<TAB>z"
python3 - "$OUT/vmstat.txt" "$OUT/vmstat-bad.txt" "$OUT/vmstat-zero.txt" <<'PY'
import re, sys
lines = open(sys.argv[1], "r", errors="replace").read().splitlines()
hdr1 = ("procs -----------memory(KiB)---------- ------io------ "
        "----system---- ----cpu----")
hdr2 = (" r  b   free  cache   pool   used    rd   wr  prd  pwr   in"
        "    cs    sy us sy id")
ok = (len(lines) == 5 and lines[0].rstrip() == hdr1 and
      lines[1].rstrip() == hdr2)
rows = []
for ln in lines[2:]:
    f = ln.split()
    rows.append(f)
    ok = ok and len(f) == 16 and all(re.fullmatch(r"\d+", x) for x in f)
for f in rows:
    us, sy, idp = int(f[13]), int(f[14]), int(f[15])
    ok = ok and 0 <= us <= 100 and 0 <= sy <= 100 and 0 <= idp <= 100
    ok = ok and 97 <= us + sy + idp <= 101
bad = open(sys.argv[2], "r", errors="replace").read()
zero = open(sys.argv[3], "r", errors="replace").read()
ok = ok and "invalid delay" in bad and "invalid count" in zero
print(f"vmstat_rows={len(rows)} ok={1 if ok else 0}")
sys.exit(0 if ok else 1)
PY
check $? "vmstat 1 3: 2 headers + 3 numeric 16-field rows, sane percentages; invalid delay/count diagnostics"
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
emu_container_cleanup
left=$(docker ps -a --filter name="$CONTAINER" --format '{{.Names}}' | wc -l)
check "$([ "$left" = 0 ] && echo 0 || echo 1)" "0 leftover $CONTAINER containers" "(left=$left)"
echo "== leftover $CONTAINER containers: $left ==" >>"$SC"
echo "== checks: $FAILED failed ==" >>"$SC"
cat "$SC"
if [ "$FAILED" = 0 ]; then echo "test-a21851-tools-mame: PASS"; exit 0; fi
echo "test-a21851-tools-mame: FAIL ($FAILED checks; see $SC)" >&2
exit 1
