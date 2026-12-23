#!/usr/bin/env python3
"""A2-982: the kernel's chip sockets on a booted HOST card, against sim.c's W5100 socket model,
and what they cost next to the same transfer through a broker process and a pipe.

usage: check-direct-ksock.py SIM SPROM CARD ROOT [--bench BYTES]"""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

SOURCE = 6000           # bytes the source port sends in the checks
MHZ = 1.020484


def pattern(n):
    return bytes((i * 7 + (i >> 8)) & 255 for i in range(n))


def run(tmp, sim, sprom, card, command, chip):
    # A2-1247: stop the AUTO getty first -- the bulkirq case drives the SSC itself.
    (tmp / 'ks.msh').write_text(f'service getty stop\n{command} >/tmp/o 2>&1\nclear\ncat /tmp/o\necho KSD""ONE\n')
    disk = tmp / 'run.hdv'
    shutil.copyfile(card, disk)
    # A2-1246: the four-socket assertions need no boot-time inetd holding one.
    (tmp / 'noinetd').write_text('noinetd\n')
    subprocess.run([tmp.a2minix, 'put', disk, tmp / 'noinetd', '/boot/cmdline',
                    '--mode', '644'], check=True)
    subprocess.run([tmp.a2minix, 'put', disk, tmp / 'ks.msh', '/etc/ks.msh'], check=True)
    out = subprocess.run(
        [sim, tmp / 'boot', sprom, disk, '--mockingboard', '--max', '900000000',
         '--on', 'a2e0$', r'msh /etc/ks.msh\r', '--until', 'KSDONE', *chip],
        capture_output=True, check=True, timeout=600).stdout.decode('latin1')
    screen = '\n'.join(m[1].rstrip() for m in re.finditer(r'(?m)^SCREEN +\d+\|(.*)$', out))
    sinks = [(int(a), int(b)) for a, b in re.findall(r'(?m)^W5NET \d .*sunk=(\d+) sum=(\d+)', out)]
    marks = {int(a): int(b) for a, b in re.findall(r'(?m)^MARK (\d+) @(\d+)', out)}
    if '--bulk-irq' in chip:
        results = re.findall(r'(?m)^BULK IRQ path=(\d+) entry=(\d+) latency=(\d+) mapped=(\d+)$', out)
        print('bulk IRQ paths (request to vector/SSC DATA, cycles):',
              ', '.join(f'{path}={entry}/{latency}' for path, entry, latency, _ in sorted(results)))
        if (sorted(int(path) for path, _, _, _ in results) != list(range(6)) or
                any(not 0 < int(entry) <= 40 or int(latency) > 150 or mapped != '1'
                    for _, entry, latency, mapped in results) or
                'WIRE arrived=6 taken=6 overruns=0' not in out):
            raise SystemExit('bulk IRQ timing or byte delivery failed:\n' + out)
    clients = re.search(r'(?m)^W5NET clients=(\d+) served=(\d+) left=([\d,]+)', out)
    served = ' '.join(clients.groups()) if clients else ''

    fins = sum(int(f) for f in re.findall(r'(?m)^W5NET \d .*fins=(\d+)', out))
    return screen, sum(a for a, _ in sinks), sum(b for _, b in sinks), marks, fins, served


class Scratch(type(Path())):
    a2minix = None


def main():
    sim, sprom, card, root = map(Path, sys.argv[1:5])
    bench = int(sys.argv[6]) if sys.argv[5:6] == ['--bench'] else 0
    good = True
    with tempfile.TemporaryDirectory() as directory:
        tmp = Scratch(directory)
        tmp.a2minix = root / 'build/tools/a2minix'
        subprocess.run([root / 'sdk/maux/bin/mos-maux-clang', '-Os', '-o', tmp / 'ksockt',
                        root / 'os/maux/direct/test/ksockt.c'], check=True)
        base = tmp / 'card.hdv'
        shutil.copyfile(card, base)
        # gid 2048: the load address $0800, as the tools on the card carry it
        subprocess.run([tmp.a2minix, 'put', base, tmp / 'ksockt', '/bin/ksockt', '--mode', '755',
                        '--gid', '2048'], check=True)
        with base.open('rb') as f:
            (tmp / 'boot').write_bytes(f.read(512))

        screen, sunk, total, _, fins, _ = run(tmp, sim, sprom, base, f'ksockt test {SOURCE}',
                                           ['--w5100', '3', '--w5100-net', str(SOURCE)])
        result = re.search(r'KSOCKT (\d+)/(\d+)', screen)
        want = pattern(100) * 2 + pattern(4096)
        passed = (result and result[1] == result[2] and (sunk, total) == (len(want), sum(want))
                  and fins >= 8)
        print(f'ksock checks: {result[0] if result else "no result"}, peer took {sunk} B '
              f'(sum {total}), {fins} FINs: {"ok" if passed else "FAIL"}')
        if not passed:
            print(screen)
        good &= bool(passed)

        screen = run(tmp, sim, sprom, base, 'ksockt bulkirq',
                     ['--w5100', '3', '--w5100-net', str(SOURCE), '--ssc', '/dev/null',
                      '--ssc-wire', '/dev/null', '0', '--bulk-irq'])[0]
        passed = 'KSOCKT 6/6' in screen
        print('bulk IRQ disk, chip and serial payloads:', 'ok' if passed else 'FAIL')
        if not passed:
            print(screen)
        good &= passed

        # A2-986: listeners, against sim.c's scripted clients
        screen, *_, served = run(tmp, sim, sprom, base, 'ksockt server',
                                 ['--w5100', '3', '--w5100-net', '--w5100-clients', '7'])
        result = re.search(r'KSOCKT (\d+)/(\d+)', screen)
        # nine connections: the one to 7779 sends and leaves, so eight take an echo
        passed = bool(result) and result[1] == result[2] and served == '9 8 0,0,0'
        print(f'ksock listeners: {result[0] if result else "no result"}, clients {served}: '
              f'{"ok" if passed else "FAIL"}')
        if not passed:
            print(screen)
        good &= passed

        # the hook's owner: none, a CoGS alone, and a W5100 beside a CoGS
        for what, command, chip, count in (
                ('without a chip', 'ksockt nodev', [], 2),
                ('a CoGS alone', 'ksockt nosys', ['--cogs', '5'], 2),
                # A2-1303: ksockt gained the A2-1296 1034-byte whole-datagram
                # echo and 2049 refusal (+2 checks); the count is the suite's.
                ('a W5100 and a CoGS', f'ksockt test {SOURCE}',
                 ['--w5100', '3', '--w5100-net', str(SOURCE), '--cogs', '5'], 57)):
            screen = run(tmp, sim, sprom, base, command, chip)[0]
            passed = f'KSOCKT {count}/{count}' in screen
            print(f'ksock {what}: {"ok" if passed else "FAIL"}')
            if not passed:
                print(screen)
            good &= passed

        # A2-1498: the inetd shape -- a connection on a spawned child's stdio;
        # the fd table and all four chip sockets must come back.
        screen = run(tmp, sim, sprom, base, 'ksockt wedge',
                     ['--w5100', '3', '--w5100-net', '7'])[0]
        result = re.search(r'KSOCKT (\d+)/(\d+)', screen)
        passed = bool(result) and result[1] == result[2] == '6'
        print(f'ksock socket stdio spawn and reclaim: {"ok" if passed else "FAIL"}')
        if not passed:
            print(screen)
        good &= passed

        # A2-3085/A2-3473: repeated spawn/kill/connect/disconnect cycles must
        # reclaim sockets, OFT/pipe slots and fds BEFORE the kill is reaped,
        # and restore banks/descriptors to baseline after every cycle.
        screen = run(tmp, sim, sprom, base, 'ksockt stress 6',
                     ['--w5100', '3', '--w5100-net'])[0]
        result = re.search(r'KSOCKT (\d+)/(\d+)', screen)
        passed = bool(result) and result[1] == result[2] and 'FAIL' not in screen
        print(f'ksock spawn/kill/connect/disconnect stress: '
              f'{result[0] if result else "no result"}: {"ok" if passed else "FAIL"}')
        if not passed:
            print(screen)
        good &= bool(passed)

        for mode, what in (('rx', 'direct receive'), ('brx', 'brokered receive'),
                           ('tx', 'direct send'), ('btx', 'brokered send')) if bench else ():
            screen, sunk, total, marks, *_ = run(
                tmp, sim, sprom, base, f'ksockt {mode} {bench}',
                ['--w5100', '3', '--w5100-net', str(bench)])
            passed = f'moved {bench}' in screen and 1 in marks and 2 in marks
            if mode.endswith('tx'):
                want = (pattern(4096) * (bench // 4096 + 1))[:bench]
                passed = passed and (sunk, total) == (bench, sum(want))
            if passed:
                cycles = marks[2] - marks[1]
                print(f'ksock {what:17s} {bench} B {cycles:9d} cycles {cycles / bench:7.2f} cyc/B '
                      f'{bench / cycles * MHZ * 1000:7.2f} kB/s')
            else:
                print(f'ksock {what}: FAIL\n{screen}')
            good &= bool(passed)
    if not good:
        sys.exit('check-direct-ksock: FAIL')
    print('check-direct-ksock: PASS')


if __name__ == '__main__':
    main()
