#!/usr/bin/env bash
# test-a22085-ls-mame.sh -- A2-2085 before/after `ls` latency + output
# parity in ONE boot.
#
# Stages a copy of CARD (the A2-2085 workstation card, /bin/ls = head) with
# the base card's /bin/ls as /root/ls-base and scripts/a22085-ls-timing.msh
# as /root/a22085.msh, boots it once (MAME, or the sim.c harness with
# --sim: HOST, 0 MAME boots), then scores the guest log:
#   * every ROW has a `time -p` real/user/sys triple;
#   * non-long stdout is byte-identical; long fields match and the head's
#     12-char date is checked against base's full YYYY-MM-DD HH:MM date/TZ;
#   * prints the before/after table.
#
# usage: test-a22085-ls-mame.sh --card HEAD.hdv --base BASE.hdv [--sim]
#                               [--out DIR] [--frames N] [--secs N]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/emu-container.sh"
IMG="" BASEIMG="" SIM=0
OUT="$ROOT/build/a22085-ls"
FRAMES="${A22085_FRAMES:-60000}"
SECS="${A22085_SECS:-1500}"
while [ $# -gt 0 ]; do
    case "$1" in
    --card) IMG=$2; shift 2 ;;
    --base) BASEIMG=$2; shift 2 ;;
    --sim) SIM=1; shift ;;
    --out) OUT=$2; shift 2 ;;
    --frames) FRAMES=$2; shift 2 ;;
    --secs) SECS=$2; shift 2 ;;
    *) echo "usage: $0 --card HEAD.hdv --base BASE.hdv [--sim] [--out DIR] [--frames N] [--secs N]" >&2; exit 2 ;;
    esac
done
[ -f "$IMG" ] && [ -f "$BASEIMG" ] || { echo "test-a22085-ls-mame: need --card and --base" >&2; exit 2; }
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { echo "test-a22085-ls-mame: no a2minix" >&2; exit 1; }
mkdir -p "$OUT"
CARD="$OUT/card.hdv"
cp "$IMG" "$CARD"
"$A2M" cat "$BASEIMG" /bin/ls >"$OUT/ls-base.bin"
"$A2M" put "$CARD" "$OUT/ls-base.bin" /root/ls-base --mode 0755 --gid 2048 >/dev/null
"$A2M" put "$CARD" scripts/a22085-ls-timing.msh /root/a22085.msh --mode 0755 >/dev/null
"$A2M" stat "$CARD" /root/ls-base | grep -q 'gid: 2048' ||
    { echo "staged /root/ls-base lost the \$0800 load address" >&2; exit 1; }
"$A2M" cat "$CARD" /bin/ls >"$OUT/ls-head.bin"
echo "head card: $(sha256sum "$IMG" | cut -d' ' -f1)"
echo "base card: $(sha256sum "$BASEIMG" | cut -d' ' -f1)"
echo "ls head:   $(sha256sum "$OUT/ls-head.bin" | cut -d' ' -f1) $(stat -c %s "$OUT/ls-head.bin") B"
echo "ls base:   $(sha256sum "$OUT/ls-base.bin" | cut -d' ' -f1) $(stat -c %s "$OUT/ls-base.bin") B"

DISK="$OUT/run/disk.hdv"
rm -rf "$OUT/run"
mkdir -p "$OUT/run"
if ((SIM)); then
    W="$ROOT/build/a22085-sim"
    [ -x "$W/sim" ] && [ -f "$W/sp.bin" ] || { echo "test-a22085-ls-mame: build $W/sim and $W/sp.bin first" >&2; exit 1; }
    head -c 512 "$CARD" >"$OUT/run/boot"
    cp "$CARD" "$OUT/run/scratch.hdv"
    timeout "$SECS" "$W/sim" "$OUT/run/boot" "$W/sp.bin" "$OUT/run/scratch.hdv" \
        --mockingboard --max 20000000000 --on 'a2e0$' $'msh /root/a22085.msh; echo E""ND1\r' \
        --until END1 --save "$DISK" >"$OUT/run/sim.log" 2>&1
    echo "mode: HOST sim.c (0 MAME boots), rc=$?"
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a22085-ls-mame: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    export MAME_ROMPATH="$(realpath --relative-to="$ROOT" "$OUT/roms/mame")"
    CONTAINER="a2-2085-ls"
    KEYS=$'\r\rmsh /root/a22085.msh\r'
    trap 'emu_container_cleanup' EXIT INT TERM
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    echo "mode: EMU MAME (1 boot, -nothrottle), rc=$?"
fi
[ -f "$DISK" ] || { echo "test-a22085-ls-mame: no run disk" >&2; exit 1; }
for f in a22085.t o-base-root o-head-root o-base-al o-head-al o-base-an o-head-an \
         o-base-bin o-head-bin o-base-1bin o-head-1bin o-base-ld o-head-ld \
         o-base-ops o-head-ops; do
    "$A2M" cat "$DISK" "/root/$f" >"$OUT/$f" 2>/dev/null || : >"$OUT/$f"
done
python3 -I - "$OUT" <<'PY'
import os, re, sys
out = sys.argv[1]
def txt(n):
    d = open(os.path.join(out, n), 'rb').read()
    return bytes(b & 0x7F for b in d).replace(b'\r\n', b'\n').replace(b'\r', b'\n').decode('latin-1')
log = txt('a22085.t')
fails = 0
def check(ok, what):
    global fails
    print('  %s %s' % ('ok  ' if ok else 'FAIL', what))
    fails += 0 if ok else 1
check('A22085-DONE' in log, 'guest script reached A22085-DONE')

MONTHS = ("Jan", "Feb", "Mar", "Apr", "May", "Jun",
          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec")
pat = re.compile(
    r'^(?:(\d+|\?)\s+)?([-dlbcps][rwxsStT-]{9})\s+(\d+)\s+(\S+)\s+(\S+)\s+(\d+)\s+'
    r'((?:[A-Z][a-z]{2} [ 0-9]\d (?:[0-9]{2}:[0-9]{2}| \d{4}))|'
    r'(?:\d{4}-\d{2}-\d{2} \d{2}:\d{2})|-{16}|-{12})\s+(.*)$')

def dates_match(base_date, head_date):
    if set(base_date.replace(' ', '')) == {'-'}:
        return set(head_date.replace(' ', '')) == {'-'}
    bm = re.fullmatch(r'(\d{4})-(\d{2})-(\d{2}) (\d{2}):(\d{2})',
                      base_date)
    if not bm:
        return False
    by, bmo, bd, bhh, bmm = bm.groups()
    bmon = MONTHS[int(bmo) - 1]
    hm = re.fullmatch(r'([A-Z][a-z]{2}) ([ 0-9]\d) (\d{2}):(\d{2})',
                      head_date)
    if hm:
        return (hm.group(1) == bmon and int(hm.group(2)) == int(bd) and
                hm.group(3) == bhh and hm.group(4) == bmm)
    hy = re.fullmatch(r'([A-Z][a-z]{2}) ([ 0-9]\d)  (\d{4})', head_date)
    if hy:
        return (hy.group(1) == bmon and int(hy.group(2)) == int(bd) and
                hy.group(3) == by)
    return False

def long_listing_matches(base_text, head_text):
    brows = base_text.splitlines()
    hrows = head_text.splitlines()
    if len(brows) != len(hrows):
        return False
    for bline, hline in zip(brows, hrows):
        bm = pat.match(bline)
        hm = pat.match(hline)
        if bm is None or hm is None:
            if bline != hline:
                return False
            continue
        bino, bmode, bnl, buser, bgrp, bsz, bdate, bname = bm.groups()
        hino, hmode, hnl, huser, hgrp, hsz, hdate, hname = hm.groups()
        if ((bino or '', bmode, bnl, buser, bgrp, bsz, bname) !=
                (hino or '', hmode, hnl, huser, hgrp, hsz, hname)):
            return False
        if not dates_match(bdate, hdate):
            return False
    return True

rows = {}
for m in re.finditer(r'ROW (\S+)\n(.*?)(?=ROW |A22085-DONE)', log, re.S):
    t = dict(re.findall(r'(?m)^(real|user|sys) +([0-9.]+)', m.group(2)))
    rows[m.group(1)] = t
pairs = [('root', 'ls /'), ('al-root', 'ls -al /'), ('an-root', 'ls -an /'),
         ('bin', 'ls /bin'), ('1-bin', 'ls -1 /bin'),
         ('ld', 'ls -ld / /bin /etc/passwd /nope'),
         ('ops', 'ls -l /etc/passwd /nope /etc /tmp')]
files = {'root': 'root', 'al-root': 'al', 'an-root': 'an', 'bin': 'bin',
         '1-bin': '1bin', 'ld': 'ld', 'ops': 'ops'}
long_keys = {'al-root', 'an-root', 'ld', 'ops'}
print('%-36s %20s %20s' % ('command', 'base real/user/sys', 'head real/user/sys'))
for key, label in pairs:
    b = rows.get('base-ls-' + key, {}); h = rows.get('head-ls-' + key, {})
    fmt = lambda t: '/'.join(t.get(k, '?') for k in ('real', 'user', 'sys'))
    print('%-36s %20s %20s' % (label, fmt(b), fmt(h)))
    check(all(k in b and k in h for k in ('real', 'user', 'sys')), 'timed both: ' + label)
    ob, oh = txt('o-base-' + files[key]), txt('o-head-' + files[key])
    if key in long_keys:
        check(long_listing_matches(ob, oh) and (ob != '' or key in ('ld', 'ops')),
              'stdout same long fields + exact date/TZ base vs head (A2-4194 format): %s (%d B)' % (label, len(oh)))
    else:
        check(ob == oh and (ob != '' or key in ('ld', 'ops')),
              'stdout byte-identical base vs head: %s (%d B)' % (label, len(oh)))
check(log.count("cannot access '/nope'") == 4,
      "missing operand diagnosed by both binaries in both rows")
print('test-a22085-ls: %s' % ('PASS' if not fails else 'FAIL (%d)' % fails))
sys.exit(1 if fails else 0)
PY
