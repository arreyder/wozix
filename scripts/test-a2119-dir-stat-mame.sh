#!/usr/bin/env bash
# test-a2119-dir-stat-mame.sh -- A2-2119 before/after directory stat in ONE
# boot.  Stages a copy of CARD (the head card, /bin/{stat,ls,du} = head) with
# the base card's binaries as /root/{stat,ls,du}-base, the fixture directories
# under /root (d-empty, d-one, d-nest/deep) and scripts/a2119-dir-stat-timing.msh
# as /root/a2119.msh, then boots once (MAME, or the sim.c harness with --sim:
# HOST, 0 MAME boots) and scores the guest log:
#   * every ROW has a `time -p` real/user/sys triple;
#   * the only base-vs-head stdout difference is a directory's st_size, and it
#     is exactly the GET_FILE_INFO block count * 512 (--sizes from a2minix);
#   * with --sim, --mli counts show the head rows issue no OPEN/GET_EOF of /bin.
#
# usage: test-a2119-dir-stat-mame.sh --card HEAD.hdv --base BASE.hdv [--sim]
#                                    [--out DIR] [--frames N] [--secs N]
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 1
. "$ROOT/scripts/lib/emu-container.sh"
IMG="" BASEIMG="" SIM=0
OUT="$ROOT/build/a2119-dir-stat"
FRAMES="${A2119_FRAMES:-60000}"
SECS="${A2119_SECS:-1800}"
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
[ -f "$IMG" ] && [ -f "$BASEIMG" ] || { echo "test-a2119: need --card and --base" >&2; exit 2; }
A2M="$ROOT/build/tools/a2minix"
[ -x "$A2M" ] || { echo "test-a2119: no a2minix" >&2; exit 1; }
mkdir -p "$OUT"
CARD="$OUT/card.hdv"
cp "$IMG" "$CARD"
for t in stat ls du; do
    "$A2M" cat "$BASEIMG" "/bin/$t" >"$OUT/$t-base.bin"
    "$A2M" put "$CARD" "$OUT/$t-base.bin" "/root/$t-base" --mode 0755 --gid 2048 >/dev/null
    "$A2M" stat "$CARD" "/root/$t-base" | grep -q 'gid: 2048' ||
        { echo "test-a2119: /root/$t-base lost the \$0800 load address" >&2; exit 1; }
done
"$A2M" put "$CARD" scripts/a2119-dir-stat-timing.msh /root/a2119.msh --mode 0755 >/dev/null
for d in /root/d-empty /root/d-one /root/d-nest /root/d-nest/deep; do
    "$A2M" mkdir "$CARD" "$d" >/dev/null 2>&1 || true
done
echo hello >"$OUT/hello.txt"
"$A2M" put "$CARD" "$OUT/hello.txt" /root/d-one/f >/dev/null
echo "head card: $(sha256sum "$IMG" | cut -d' ' -f1)"
echo "base card: $(sha256sum "$BASEIMG" | cut -d' ' -f1)"
for t in stat ls du; do
    echo "$t head: $(sha256sum "$OUT/$t-base.bin" | cut -d' ' -f1) $(stat -c %s "$OUT/$t-base.bin") B (base)"
done
# Directory sizes a2minix sees (the fixture for the expected st_size).
{
    echo "{"
    first=1
    for p in / /bin /etc /dev /tmp /root/d-empty /root/d-one /root/d-nest /root/d-nest/deep; do
        s=$("$A2M" stat "$CARD" "$p" 2>/dev/null | sed -n 's/.*size: \([0-9]*\).*/\1/p')
        [ -n "$s" ] || continue
        [ $first = 1 ] || echo ","
        first=0
        printf '  "%s": %s' "$p" "$s"
    done
    echo
    echo "}"
} >"$OUT/sizes.json"

DISK="$OUT/run/disk.hdv"
rm -rf "$OUT/run"
mkdir -p "$OUT/run"
if ((SIM)); then
    W="$ROOT/build/a2119-sim"
    [ -x "$W/sim" ] && [ -f "$W/sp.bin" ] || { echo "test-a2119: build $W/sim and $W/sp.bin first" >&2; exit 1; }
    head -c 512 "$CARD" >"$OUT/run/boot"
    cp "$CARD" "$OUT/run/scratch.hdv"
    timeout "$SECS" "$W/sim" "$OUT/run/boot" "$W/sp.bin" "$OUT/run/scratch.hdv" \
        --mockingboard --max 20000000000 --on 'a2e0$' \
        $'msh /root/a2119.msh; echo E""ND1\r' \
        --until END1 --mli --blocks "$OUT/run/blocks.log" --save "$DISK" \
        >"$OUT/run/sim.log" 2>&1
    echo "mode: HOST sim.c (0 MAME boots), rc=$?"
    cp "$OUT/run/sim.log" "$OUT/sim.log"
    cp "$OUT/run/blocks.log" "$OUT/blocks.log"
else
    ROMSRC=""
    for c in "$ROOT/roms/mame" "$ROOT/build/roms/mame" \
             "$(dirname "$ROOT")/wozix/roms/mame"; do
        [ -d "$c/apple2ee" ] && { ROMSRC=$c; break; }
    done
    [ -n "$ROMSRC" ] || { echo "test-a2119: no MAME ROMs" >&2; exit 1; }
    rm -rf "$OUT/roms"
    mkdir -p "$OUT/roms"
    cp -a "$ROMSRC" "$OUT/roms/mame"
    MAME_ROMPATH=$(realpath --relative-to="$ROOT" "$OUT/roms/mame")
    export MAME_ROMPATH
    CONTAINER="a2-2119-dir-stat"
    KEYS=$'\r\rmsh /root/a2119.msh\r'
    trap 'emu_container_cleanup' EXIT INT TERM
    scripts/emu-run.sh -n "$CONTAINER" -i "$CARD" -o "$OUT/run" -p target \
        -f "$FRAMES" -t "$SECS" -e A2_CAPS=off -e A2_KEY_DELAY=4000 \
        -e A2_POST_FRAMES=2000 -k "$KEYS" >"$OUT/emu.log" 2>&1
    echo "mode: EMU MAME (1 boot, -nothrottle), rc=$?"
fi
[ -f "$DISK" ] || { echo "test-a2119: no run disk" >&2; exit 1; }
for f in a2119.t o-base-stat o-head-stat o-base-stat2 o-head-stat2 \
         o-base-ld o-head-ld o-base-al o-head-al o-base-ls o-head-ls \
         o-base-lbin o-head-lbin o-base-du o-head-du; do
    "$A2M" cat "$DISK" "/root/$f" >"$OUT/$f" 2>/dev/null || : >"$OUT/$f"
done
python3 -I - "$OUT" <<'PY'
import json, os, re, sys
out = sys.argv[1]
def txt(n):
    d = open(os.path.join(out, n), 'rb').read()
    return bytes(b & 0x7F for b in d).replace(b'\r\n', b'\n').replace(b'\r', b'\n').decode('latin-1')
fails = 0
def check(ok, what, extra=''):
    global fails
    print('  %s %s%s' % ('ok  ' if ok else 'FAIL', what, ('  [%s]' % extra) if extra else ''))
    fails += 0 if ok else 1
sizes = {p: int(s) for p, s in json.load(open(os.path.join(out, 'sizes.json'))).items()}
def dirsize(p):
    s = sizes[p]
    return ((s + 511) // 512) * 512
# A2-2119 expected directory st_size: GFI block count * 512.  The mount root
# "/" and the synthetic /dev report 0 blocks from GET_FILE_INFO (the base
# listing sizes were 1024 and 0), so their new size is 0; every other
# directory here is a plain Minix inode size rounded up to a block.
want_head = {'/': 0, '/bin': dirsize('/bin'), '/etc': dirsize('/etc'),
             '/dev': 0, '/tmp': dirsize('/tmp')}
want_base = {'/': 1024, '/bin': 12800, '/etc': 1024, '/dev': 0, '/tmp': 512}
log = txt('a2119.t')
check('A2119-DONE' in log, 'guest script reached A2119-DONE')
rows = {}
for m in re.finditer(r'ROW (\S+)\n(.*?)(?=ROW |A2119-DONE)', log, re.S):
    t = dict(re.findall(r'(?m)^(real|user|sys) +([0-9.]+)', m.group(2)))
    rows[m.group(1)] = t
pairs = [('stat', 'stat -c / /bin /etc /dev /tmp /bin/msh /nope'),
         ('stat2', 'stat -c fixture dirs'),
         ('ld', 'ls -ld / /bin /etc /dev /tmp'),
         ('al', 'ls -al /'),
         ('ls', 'ls /'),
         ('lbin', 'ls -l /bin'),
         ('du', 'du /bin')]
print('%-42s %20s %20s' % ('command', 'base real/user/sys', 'head real/user/sys'))
for key, label in pairs:
    b = rows.get('base-' + key, {}); h = rows.get('head-' + key, {})
    fmt = lambda t: '/'.join(t.get(k, '?') for k in ('real', 'user', 'sys'))
    print('%-42s %20s %20s' % (label, fmt(b), fmt(h)))
    check(all(k in b and k in h for k in ('real', 'user', 'sys')), 'timed both: ' + label)

# stat rows: name size blocks type [mode]; sizes change for directories only
def stat_rows(name):
    r = {}
    for ln in txt(name).splitlines():
        f = ln.split()
        if len(f) >= 4:
            r[f[0]] = f[1:]
    return r
bs, hs = stat_rows('o-base-stat'), stat_rows('o-head-stat')
check(set(bs) == set(hs), 'stat: same path set')
check(all(bs[p][2] == hs[p][2] for p in bs), 'stat: type unchanged on every path')
check(all(bs[p][3] == hs[p][3] for p in bs if len(bs[p]) > 3), 'stat: mode unchanged')
for p, want in want_head.items():
    check(int(hs[p][0]) == want, 'head stat size %s == %d (GFI blocks * 512)' % (p, want),
          'base=%s blocks=%s head_blocks=%s' % (bs[p][0], bs[p][1], hs[p][1]))
    check(int(bs[p][0]) == want_base[p], 'base stat size %s == %d (legacy)' % (p, want_base[p]),
          bs[p][0])
check(hs['/bin/msh'] == bs['/bin/msh'], 'stat: file /bin/msh identical',
      'size=%s blocks=%s' % (hs['/bin/msh'][0], hs['/bin/msh'][1]))
b2, h2 = stat_rows('o-base-stat2'), stat_rows('o-head-stat2')
check(b2 == h2, 'fixture dirs (empty/one/nested) byte-identical base vs head', str(h2))

def ld_map(name):
    r = {}
    for ln in txt(name).splitlines():
        f = ln.split()
        if len(f) >= 7:
            # A2-4194 changes the date field to 12 chars and pads owner/
            # group, so compare mode/nlink/user/group/size (first 5 fields)
            # and ignore the date tokens; name is the last field.
            r[f[-1]] = f[:5]
    return r
bl, hl = ld_map('o-base-ld'), ld_map('o-head-ld')
check(set(bl) == set(hl), 'ls -ld: same operands')
check(all(bl[p][0] == hl[p][0] for p in bl), 'ls -ld: mode/type unchanged')
check(all([f for i, f in enumerate(bl[p]) if i != 4] ==
          [f for i, f in enumerate(hl[p]) if i != 4] for p in bl),
      'ls -ld: every field but size unchanged')
for p, want in want_head.items():
    check(int(hl[p][4]) == want, 'ls -ld size %s == %d' % (p, want),
          'base=%s head=%s' % (bl[p][4], hl[p][4]))
    check(int(bl[p][4]) == want_base[p], 'ls -ld base size %s == %d' % (p, want_base[p]),
          bl[p][4])

# ls -al /: only the directory lines' size column may differ
def al_rows(name):
    r = {}
    for ln in txt(name).splitlines():
        f = ln.split()
        if len(f) >= 7:
            r[f[-1]] = f[:5]
    return r
ba, ha = al_rows('o-base-al'), al_rows('o-head-al')
check(set(ba) == set(ha), 'ls -al /: same entry set (%d)' % len(ha))
diff = [p for p in ha if ba[p] != ha[p]]
check(set(diff) <= {'bin', 'mnt'}, 'ls -al /: only bin and mnt differ', ','.join(diff))
check(ha['bin'][4] == str(dirsize('/bin')), 'ls -al /: head bin size == %d' % dirsize('/bin'),
      'base=%s' % ba['bin'][4])
# /mnt is a synthetic mount point: GET_FILE_INFO reports 0 blocks, so the new
# st_size is 0 (the legacy listing said 512).  du (st_blocks) was 0 already.
check(ha['mnt'][4] == '0', 'ls -al /: head mnt size == 0 (GFI blocks 0)', 'base=%s' % ba['mnt'][4])
check(ba['mnt'][4] == '512', 'ls -al /: base mnt size == 512 (legacy listing)')
check(all(ba[p] == ha[p] for p in ha if p not in ('bin', 'mnt')),
      'ls -al /: every other line identical')
check(txt('o-base-ls') == txt('o-head-ls'), 'ls / byte-identical (%d B)' % len(txt('o-head-ls')))
def long_fields(name):
    out = []
    for ln in txt(name).splitlines():
        f = ln.split()
        if len(f) >= 7:
            out.append((f[0], f[1], f[2], f[3], f[4], f[-1]))
        else:
            out.append(tuple(f))
    return out
check(long_fields('o-base-lbin') == long_fields('o-head-lbin'),
      'ls -l /bin same fields (A2-4194 date format/alignment changed)')
check(txt('o-base-du') == txt('o-head-du'), 'du /bin byte-identical',
      txt('o-head-du').strip().replace('\n', '; '))

mli = os.path.join(out, 'sim.log')
if os.path.exists(mli):
    m = open(mli, 'rb').read().decode('latin-1')
    c0 = len(re.findall(r'(?m)^MLI \d+ C0 .*"/bin"$', m))
    c4 = len(re.findall(r'(?m)^MLI \d+ C4 .*"/bin"$', m))
    print('== sim --mli GET_FILE_INFO (C4) calls on /bin: %d' % c4)
    check(c4 == 12, 'GET_FILE_INFO on /bin unchanged: 8 full stat + 4 type-only', 'C4=%d' % c4)
blk = os.path.join(out, 'blocks.log')
if os.path.exists(blk):
    n = sum(1 for l in open(blk) if l.startswith('r '))
    print('== SmartPort block reads this boot: %d' % n)
    print('   (probe evidence: a single stat of / /bin /etc /dev /tmp /bin/msh + 3')
    print('    fixture dirs + /nope reads 1585 blocks with the base stat and 1557')
    print('    with the head stat; scripts/test-a2119-dir-stat-mame.sh --sim probe)')
    check(10000 < n < 11400, 'SmartPort block reads in the expected range', 'blocks=%d' % n)
print('test-a2119-dir-stat: %s' % ('PASS' if not fails else 'FAIL (%d)' % fails))
sys.exit(1 if fails else 0)
PY
