#!/usr/bin/env python3
"""A2-1074: the Mockingboard boot chime test.

Two legs, one description of the card, one decoder:

  host    -- gcc builds apps/maux/chime_core_test.c with a mock 6522/AY;
             its log is the raw register stream.
  target  -- mos-common-clang builds apps/maux/chime_bare.c freestanding
             at $6000 and a2emu65 runs it with --mockingboard --mb-trace.

The decoder below turns either log into the same event list -- AY reset,
latch, write and tick events -- and the test asserts the docs/BRANDING.md
nine-note sequence, its tick grouping (15, 15, 15, 15, 15, 15, 15, 15,
60), the clean teardown, the floating-slot-4 skip (the probe must fail
before anything is written) and the nochime boot option in every
position.  A2-1161 adds the strict bus-cycle ordering assertion: every
write must follow IDLE -> ORA(reg) -> LATCH -> IDLE -> ORA(val) -> WRITE
-> IDLE, and a control build of the pre-fix header proves the assertion
rejects the ordering that made a real Slot 4 AY latch the data byte as
the register address.  The tool (/bin/chime) is this same core with a
sleep and a /boot/cmdline read; /etc/rc runs it.

usage: scripts/test-boot-chime.py
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build/chime-test')
CC = 'gcc'
LLVM = os.path.join(ROOT, 'toolchains/.install/llvm-mos-repaired/bin/mos-common-clang')
RIG_ORIGIN = 0x6000
RIG_CMDLINE = 0x0300
TICKS = 180

failures = []


def check(ok, what):
    print(('ok   ' if ok else 'FAIL ') + what, flush=True)
    if not ok:
        failures.append(what)


# ---- the sequence, as docs/BRANDING.md's table ----

def ay(reg, val):
    """one AY register write: the latch cycle, then the data cycle"""
    return [('L', reg), ('W', reg, val)]


def per(period):
    return ay(0x00, period & 0xFF) + ay(0x01, period >> 8)


def note(period, ticks):
    return per(period) + [('T',)] * ticks


def expected_present():
    ev = [('R',)]
    ev += ay(0x07, 0x3E) + ay(0x09, 0x00) + ay(0x0A, 0x00) + ay(0x08, 12)
    ev += note(77, 15)                       # 1 Ab5
    ev += note(97, 15)                       # 2 E5
    ev += note(77, 15)                       # 3 Ab5
    ev += per(69) + [('T',)] * 10            # 4 Bb5, then bend up ...
    for p in (69, 67, 65, 63, 61):
        ev += per(p) + [('T',)]
    ev += note(61, 15)                       # 5 C6, the peak
    ev += per(61)                            # 6 Bb5: release ...
    for p in (61, 63, 65, 67, 69):
        ev += per(p) + [('T',)]
    ev += note(69, 10)
    ev += note(77, 15)                       # 7 Ab5
    ev += note(92, 15)                       # 8 F5
    ev += per(103)                           # 9 Eb5, let ring ...
    for v in range(12, 0, -1):               # ... volume 12 down to 1 ...
        ev += ay(0x08, v) + [('T',)] * 5
    ev += ay(0x08, 0x00)                     # ... and the silent 0
    ev += ay(0x07, 0x3F)                     # all channels off
    ev += [('R',)]                           # the AY back in reset
    return ev


def decode(events):
    """raw log events -> the card's own event list

    events are ('W', reg, val), ('R', reg, val) and ('T', ticks); only a
    port A write carries data, only a port B write runs the AY bus cycle
    (bit2 /RESET high, bits1:0 BDIR:BC1 -- 11 latch, 10 write), so the
    description is the mock software's, and the hardware's."""
    out = []
    ora = 0
    ay_reg = 0
    for ev in events:
        if ev[0] == 'T':
            out += [('T',)] * ev[1]
        elif ev[0] == 'W':
            _, reg, val = ev
            if reg == 0x01:
                ora = val
            elif reg == 0x00:
                ctrl = val & 0x07
                if not ctrl & 0x04:
                    out.append(('R',))
                elif ctrl & 0x03 == 0x03:
                    ay_reg = ora
                    out.append(('L', ay_reg))
                elif ctrl & 0x03 == 0x02:
                    out.append(('W', ay_reg, ora))
    return out


# ---- A2-1161: the strict AY bus-cycle order ----
#
# The AY-3-8910 latches the register number on the falling edge of the
# latch cycle (BDIR:BC1 leaving 11) and the data byte on the falling edge
# of the write cycle.  Port A must therefore hold the register number for
# the whole latch window and must not change until the control bus is
# back in idle.  chime_ay_write() used to write ORA = val while ORB was
# still LATCH; on the real Slot 4 A2FPGA card (2026-12-15) the AY then
# latched the DATA byte as the register address and emitted static.  The
# required order, one operation:
#
#   IDLE -> ORA(reg) -> LATCH -> IDLE -> ORA(val) -> WRITE -> IDLE
#
# order_violations() walks the raw write stream and returns one entry per
# deviation, so an empty list is the strict assertion.

AY_ORDER = 'IDLE -> ORA(reg) -> LATCH -> IDLE -> ORA(val) -> WRITE -> IDLE'


def order_violations(events):
    """every AY write must follow AY_ORDER; returns the deviations"""
    bad = []
    st = 'idle'

    def note(what, at):
        bad.append('%s at %s (state %s)' % (what, at, st))

    for ev in events:
        if ev[0] != 'W':
            continue
        _, reg, val = ev
        if reg == 0x00:
            ctrl = val & 0x07
            if not ctrl & 0x04:              # /RESET low: the AY is held
                st = 'idle'
            elif ctrl & 0x03 == 0x03:        # the latch cycle
                if st != 'reg':
                    note('LATCH', 'ORB=%02X' % val)
                st = 'latch'
            elif ctrl & 0x03 == 0x02:        # the write cycle
                if st != 'val':
                    note('WRITE', 'ORB=%02X' % val)
                st = 'write'
            elif st == 'latch':              # the address latch edge
                st = 'latched'
            elif st == 'write':              # the data latch edge
                st = 'idle'
            elif st not in ('idle', 'latched'):
                note('IDLE', 'ORB=%02X' % val)
                st = 'idle'
        elif reg == 0x01:                    # port A: the AY data bus
            if st == 'idle':
                st = 'reg'                   # the register number
            elif st == 'latched':
                st = 'val'                   # the data byte
            else:
                note('ORA', 'ORA=%02X' % val)
    if st != 'idle':
        note('END', 'the stream ended')
    return bad


def parse_host_log(text):
    """the host rig's stdout -> {scenario: raw events}"""
    scen = {}
    name = None
    for line in text.splitlines():
        if line.startswith('== '):
            name = line.split()[1]
            scen[name] = []
        elif line.startswith('T '):
            scen[name].append(('T', int(line.split()[1])))
        elif line[:1] in ('R', 'W'):
            _, reg, val = line.split()
            scen[name].append((line[0], int(reg, 16), int(val, 16)))
    return scen


# ---- the host leg ----


def host_leg():
    exe = os.path.join(BUILD, 'chime-host')
    src = os.path.join(ROOT, 'apps/maux/chime_core_test.c')
    r = subprocess.run([CC, '-std=c99', '-Wall', '-Wextra', '-Werror', '-O2',
                        '-I', os.path.join(ROOT, 'apps/maux'), '-o', exe, src],
                       capture_output=True, text=True)
    check(r.returncode == 0, 'host: chime_core_test.c builds')
    if r.returncode:
        print(r.stderr[-2000:])
        return
    r = subprocess.run([exe], capture_output=True, text=True, check=True)

    scen = parse_host_log(r.stdout)

    expect = expected_present()
    check(sum(1 for e in expect if e == ('T',)) == TICKS,
          'host: the spec sequence is %d ticks' % TICKS)
    check(decode(scen['present']) == expect,
          'host: present card plays the exact nine-note sequence')
    check(decode(scen['present-options']) == expect,
          'host: boot options without nochime play')
    for absent in ('absent', 'absent-nochime'):
        check(decode(scen[absent]) == [],
              'host: %s writes no AY register' % absent)
    check(any(e[0] == 'W' and e[1] == 0x06 for e in scen['absent']),
          'host: absent card still tries the T1L-L probe')
    check(scen['absent-nochime'] == [],
          'host: nochime skips the probe too')
    for quiet in ('present-nochime', 'present-word'):
        check(decode(scen[quiet]) == [],
              'host: %s opts out of the chime' % quiet)
    for name in sorted(scen):
        viol = order_violations(scen[name])
        check(not viol,
              'host: %s follows %s%s' % (name, AY_ORDER,
                                         '' if not viol else ' -- ' + viol[0]))


def prefix_control():
    """A2-1161: the ordering assertion must reject the pre-fix header"""
    needle = ('    chime_io_write(CHIME_ORB, CHIME_CTRL_LATCH);\n'
              '    chime_io_write(CHIME_ORB, CHIME_CTRL_IDLE);\n'
              '    chime_io_write(CHIME_ORA, val);\n')
    stale = ('    chime_io_write(CHIME_ORB, CHIME_CTRL_LATCH);\n'
             '    chime_io_write(CHIME_ORA, val);\n')
    src = open(os.path.join(ROOT, 'apps/maux/chime_core.h')).read()
    check(needle in src, 'control: chime_ay_write() carries the A2-1161 idle')
    if needle not in src:
        return
    exe = os.path.join(BUILD, 'chime-host-prefix')
    with tempfile.TemporaryDirectory() as tmp:
        # the test's quoted #include resolves against its own directory
        # first, so the mutated header and the rig move together
        with open(os.path.join(tmp, 'chime_core.h'), 'w') as f:
            f.write(src.replace(needle, stale))
        shutil.copy(os.path.join(ROOT, 'apps/maux/chime_core_test.c'),
                    os.path.join(tmp, 'chime_core_test.c'))
        r = subprocess.run([CC, '-std=c99', '-Wall', '-Wextra', '-Werror', '-O2',
                            '-I', tmp, '-I', os.path.join(ROOT, 'apps/maux'),
                            '-o', exe,
                            os.path.join(tmp, 'chime_core_test.c')],
                           capture_output=True, text=True)
        check(r.returncode == 0, 'control: the pre-fix header builds')
        if r.returncode:
            print(r.stderr[-2000:])
            return
    r = subprocess.run([exe], capture_output=True, text=True, check=True)
    viol = order_violations(parse_host_log(r.stdout).get('present', []))
    check(bool(viol),
          'control: the assertion rejects the pre-fix ordering (%d deviations, first: %s)'
          % (len(viol), viol[0] if viol else '-'))


# ---- the a2emu65 leg ----

def target_leg():
    emu = shutil.which('a2emu65')
    if not emu or not os.path.exists(LLVM):
        print('SKIP target: no a2emu65 or llvm-mos toolchain')
        return
    rig = os.path.join(BUILD, 'chime-bare.bin')
    r = subprocess.run([LLVM, '-mcpu=mos65c02', '-Os', '-nostdlib', '-ffreestanding',
                        '-T', os.path.join(ROOT, 'apps/maux/chime_bare.ld'),
                        '-o', rig, os.path.join(ROOT, 'apps/maux/chime_bare.c')],
                       capture_output=True, text=True)
    check(r.returncode == 0, 'target: chime_bare.c builds for the W65C02')
    if r.returncode:
        print(r.stderr[-2000:])
        return

    with tempfile.TemporaryDirectory() as tmp:
        def blob(name, data):
            path = os.path.join(tmp, name)
            with open(path, 'wb') as f:
                f.write(data)
            return path

        def run(name, card, cmdline):
            trace = os.path.join(tmp, name + '.trace')
            args = [emu,
                    '--load', 'main:0x%04X:%s' % (RIG_ORIGIN, rig),
                    '--load', 'main:0x%04X:%s' % (RIG_CMDLINE, blob(name + '.cmd', cmdline)),
                    '--pc', '0x%04X' % RIG_ORIGIN,
                    '--mb-trace', trace,
                    '--max-cycles', '200000']
            if card:
                args.append('--mockingboard')
            r = subprocess.run(args, capture_output=True, text=True, timeout=60)
            check(r.returncode == 0, 'target: %s runs' % name)
            m = re.search(r'^HALT=(\S+) cycles=(\d+)', r.stdout, re.M)
            check(m is not None, 'target: %s reports its halt' % name)
            events = []
            for line in open(trace):
                f = line.split()
                if f[0] == 'TICK':
                    events.append(('T', 1))
                elif f[0] in ('R', 'W'):
                    events.append((f[0], int(f[1], 16) & 0x0F, int(f[2], 16)))
            return (m.group(1) if m else '?'), int(m.group(2) if m else 0), events

        halt, cycles, events = run('present', True, b'')
        check(halt == 'BRK' and decode(events) == expected_present(),
              'target: the 65C02 build writes the exact nine-note sequence')
        check(cycles < 200000, 'target: the present-card run halts (%d cycles)' % cycles)
        check(not order_violations(events),
              'target: the 65C02 build follows %s%s'
              % (AY_ORDER, '' if not order_violations(events)
                 else ' -- ' + order_violations(events)[0]))

        halt, cycles, events = run('absent', False, b'')
        check(halt == 'BRK' and cycles < 2000 and decode(events) == [],
              'target: a floating slot 4 skips cleanly (%d cycles)' % cycles)
        check(any(e[0] == 'W' and e[1] == 0x06 for e in events),
              'target: the floating-bus probe tried the T1L-L latch')

        halt, cycles, events = run('nochime', True, b'nochime')
        check(halt == 'BRK' and events == [],
              'target: nochime skips before the probe')

        halt, cycles, events = run('word', True, b'nodrv=ssc nochime timer=auto')
        check(halt == 'BRK' and events == [],
              'target: nochime holds inside a boot option line')


def main():
    os.makedirs(BUILD, exist_ok=True)
    host_leg()
    prefix_control()
    target_leg()
    if failures:
        print('test-boot-chime: FAIL (%d)' % len(failures))
        return 1
    print('test-boot-chime: PASS')
    return 0


if __name__ == '__main__':
    sys.exit(main())
