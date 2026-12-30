#!/usr/bin/env bash
# test-a21637-sim.sh -- A2-1637 HOST simulator smoke of the timezone card.
#
# Boots a *copy* of build/disks/a2-1637-ws*.hdv in the vrEmu6502 harness (no
# MAME, no Docker), runs scripts/a21637-smoke.msh (staged at /root/t.msh),
# and checks the guest log it leaves on the volume -- the same script and the
# same checks as test-a21637-mame.sh, but with no boot spent.
#
# usage: test-a21637-sim.sh [--image PATH]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
W="$ROOT/build/a21637-sim"
IMG="$ROOT/build/disks/a2-1637-ws1.hdv"
while [ $# -gt 0 ]; do
    case "$1" in
        --image) IMG=$2; shift 2 ;;
        *) echo "usage: $0 [--image PATH]" >&2; exit 2 ;;
    esac
done
[ -f "$IMG" ] || { echo "test-a21637-sim: no image $IMG" >&2; exit 1; }
mkdir -p "$W"
A2M="$ROOT/build/tools/a2minix"

echo "== build the vrEmu6502 harness =="
gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
    os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c"
toolchains/.install/llvm-mos-repaired/bin/mos-common-clang \
    -mcpu=mos65c02 -nostdlib -T os/maux/direct/test/sp.ld -o "$W/sp.bin" \
    os/maux/direct/test/sp.S

echo "== boot and use (HOST sim, 0 MAME boots) =="
cp "$IMG" "$W/tz.hdv"
# A2-1637: type the checks instead of `msh /root/t.msh`.  The console msh is
# the LC-overlay build and spawning a second msh from it answers `msh: oom`
# in this harness (and the MAME key queue dropped the same command); each
# typed line appends its own output to the guest log, so nothing depends on
# the screen scrollback.

python3 - "$W/sim" "$W/sp.bin" "$W" "$W/tz.hdv" <<'PY'
import os, re, subprocess, sys

SIM, ROM, W, IMAGE = sys.argv[1:5]
PROMPT = 'msh$'
A2M = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(W))),
                   'build', 'tools', 'a2minix')
LOG = '/root/a21637.log'
fails = []


def run_on(disk, saved, *lines):
    """Boot `disk`, type `lines`, and save the resulting volume to `saved`."""
    boot = os.path.join(W, 'tz.boot')
    with open(disk, 'rb') as f, open(boot, 'wb') as g:
        g.write(f.read(512))
    args = steps(*lines)
    r = subprocess.run([SIM, boot, ROM, disk, '--mockingboard', '--settle',
                        '12000000', '--max', '1500000000',
                        '--save', saved, *args],
                       capture_output=True, timeout=1500)
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])
    return re.findall(r'(?m)^SCREEN +\d+\|(.*)$', r.stdout.decode('latin-1'))


def steps(*lines):
    args, wait = [], PROMPT
    for i, c in enumerate(lines, 1):
        args += ['--on', wait, c + '; echo E""ND%d\r' % i]
        wait = 'END%d' % i
    return args + ['--until', wait]


def check(ok, what, extra=()):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)
        for line in extra:
            if line:
                print('      | ' + line)


import shutil
d0 = os.path.join(W, 'tz-run0.hdv')
shutil.copyfile(IMAGE, d0)
# Boot 1: the default zone, tzset show/validate/set, the local date and the
# ls -l stamp.  Every line appends to the guest log on the volume.
d1 = os.path.join(W, 'tz-run1.hdv')
sc = run_on(d0, d1,
            'settime 2026-06-15 12:00:00; echo A21637-SETTIME-RC=$? >> ' + LOG,
            'echo hi > /root/tzfile',
            'date >> ' + LOG,
            'date -u >> ' + LOG,
            'tzset >> ' + LOG,
            'tzset -q CST6CDT; echo A21637-TZSETQ-RC=$? >> ' + LOG,
            'tzset CST6CDT >> ' + LOG,
            'date >> ' + LOG,
            'date +%F_%R_%Z_%z >> ' + LOG,
            'ls -l /root/tzfile >> ' + LOG)
# Boot 2: UTC again, then the env override and the file fallback.
d2 = os.path.join(W, 'tz-run2.hdv')
sc += run_on(d1, d2,
             'settime 2026-06-15 12:00:00; echo A21637-SETTIME-RC=$? >> ' + LOG,
             'echo hi > /root/tzfile',
             'tzset CST6CDT >> ' + LOG,
             'tzset UTC >> ' + LOG,
             'date +%H:%M_%Z >> ' + LOG,
             'export TZ=+02:00; date +%H:%M_%Z >> ' + LOG,
             'ls -l /root/tzfile >> ' + LOG,
             'export TZ=; date +%H:%M_%Z >> ' + LOG,
             'tzset -q not_a_zone; echo A21637-TZSET-BAD-RC=$? >> ' + LOG,
             'date +%F_%R_%Z_%z >> ' + LOG)
# Boot 3: close the log.
d3 = os.path.join(W, 'tz-run3.hdv')
sc += run_on(d2, d3,
             'tzset -h >/dev/null; echo A21637-TZSET-H-RC=$? >> ' + LOG,
             'date -h >/dev/null; echo A21637-DATE-H-RC=$? >> ' + LOG,
             'echo A21637-DONE >> ' + LOG)

raw = subprocess.run([A2M, 'cat', d3, LOG], capture_output=True).stdout
log = bytes(b & 0x7F for b in raw).replace(b'\r\n', b'\n').replace(b'\r', b'\n')
log = log.decode('latin-1')
lines = log.splitlines()
check('A21637-DONE' in log, 'the guest log is on the volume', lines[-6:])


def has(pat):
    return re.search(pat, log, re.M) is not None


check('A21637-SETTIME-RC=0' in log, 'settime rc=0 (known UTC instant)', lines)
check(has(r'^2026-06-15 12:\d\d UTC$'), 'date default zone is /etc/timezone UTC', lines)
check('effective:     UTC (from /etc/timezone)' in log,
      'tzset reports the effective zone and its source', lines)
check('A21637-TZSETQ-RC=0' in log, 'tzset -q accepts CST6CDT', lines)
check('/etc/timezone: CST6CDT' in log, 'tzset writes /etc/timezone', lines)
check(has(r'^now:           2026-06-15 07:\d\d:00 CDT \(UTC-05:00\)$'),
      'tzset now line is local (CDT)', lines)
check(has(r'^2026-06-15 07:\d\d CDT$'), 'date prints local time + abbreviation', lines)
check(has(r'^2026-06-15_07:\d\d_CDT_-0500$'), 'date +FORMAT %Z %z', lines)
check(has(r'^[-rwx].* Jun 15 07:\d\d /root/tzfile$'),
      'ls -l stamp is local (CST6CDT)', lines)
check(has(r'^12:\d\d_UTC$'), 'tzset UTC brings the default back', lines)
check(has(r'^14:\d\d_UTC$'), 'TZ=+02:00 env override (bare offset is east)', lines)
check(has(r'^[-rwx].* Jun 15 14:\d\d /root/tzfile$'),
      'ls -l stamp follows the env override', lines)
check(has(r'^12:\d\d_UTC$'), 'empty TZ falls back to /etc/timezone', lines)
check('A21637-TZSET-BAD-RC=2' in log, 'tzset rejects an invalid spec (exit 2)', lines)
check('A21637-TZSET-H-RC=0' in log, 'tzset -h exits 0', lines)
check('A21637-DATE-H-RC=0' in log, 'date -h exits 0', lines)
check(has(r'^2026-06-15_12:\d\d_UTC_\+0000$'),
      'the invalid spec did not change the zone', lines)

stamps = re.findall(r'^[-rwx].* (Jun 15 \d{2}:\d{2}) /root/tzfile$', log, re.M)
if len(stamps) == 2:
    import datetime
    a = datetime.datetime.strptime('2026 ' + stamps[0], '%Y %b %d %H:%M')
    b = datetime.datetime.strptime('2026 ' + stamps[1], '%Y %b %d %H:%M')
    check((b - a).total_seconds() == 25200,
          'ls -l stamp shifts by 7 h between CST and +02:00 (%s / %s)'
          % (stamps[0], stamps[1]), lines)
else:
    check(False, 'two ls -l date lines found (%r)' % stamps, lines)

print('test-a21637-sim: %s' % ('PASS' if not fails else 'FAIL (%d)' % len(fails)))
sys.exit(1 if fails else 0)
PY
