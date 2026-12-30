#!/usr/bin/env python3
"""A2-3306: plain `mount` must return on the shipped direct workstation card.

SYS_VROOT op 6 (MNTROW) used to make Bank 59 write the three mount-table
bytes into MAIN memory at the caller's aux pointer. /bin/mount's units[]
landed on the kernel's IRQ exit path, so the next interrupt hit a BRK and the
kernel parked after printing the "/" row. HOST only: the shipped 65C02 card
booted in the vrEmu6502 direct-boot simulator, once without and once with a
second unit attached.

Whether the stray write is fatal depends on the kernel layout, so the run also
dumps Main and checks that the mount table {1,0,0} never appears at the
address /bin/mount and /bin/umount keep their copy of it.

usage: python3 -I -B scripts/test-a3306-mount-list-sim.py [CARD]
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CARD = Path(sys.argv[1]) if len(sys.argv) > 1 else \
    ROOT / 'build/disks/maux-direct-workstation.hdv'
A2M = ROOT / 'build/tools/a2minix'
VR = ROOT / 'tools/vendor/vrEmu6502/src'
MOS = ROOT / 'toolchains/.install/llvm-mos-repaired/bin/mos-common-clang'
DONE = 'A3306DONE'
ROW = '/dev/s7d1 on / type minix2 (rw)\n'
# (guest command, exit status, exact serial output). The later cases prove the
# kernel survived the earlier ones.
CASES = [
    ('mount', 0, ROW),
    ('mount < /etc/fstab', 0, ROW),
    ('mount | wc -l', 0, '1\n'),
    ('mount -a', 0, ''),
    ('umount /mnt', 1, 'umount: not mounted: /mnt\n'),
    ('mount', 0, ROW),
]


def run(*argv, timeout=300):
    r = subprocess.run([str(a) for a in argv], capture_output=True,
                       timeout=timeout)
    if r.returncode:
        sys.exit('A2-3306: FAIL: %s rc=%d\n%s' % (
            argv[0], r.returncode, r.stderr.decode('latin-1')[-1500:]))
    return r


def units_addr(tool):
    """Link address of the tool's `units` buffer (lld map of this build)."""
    path = ROOT / 'build/bin/maux-llvm' / (tool + '.map')
    for line in path.read_text().splitlines() if path.is_file() else []:
        f = line.split()
        if len(f) == 5 and f[4] == 'units':
            return int(f[0], 16)
    sys.exit('A2-3306: FAIL: no `units` symbol in %s' % path)


def main():
    for p in (CARD, A2M, MOS, VR / 'vrEmu6502.c'):
        if not p.is_file():
            sys.exit('A2-3306: FAIL: missing %s' % p)
    failed = 0
    with tempfile.TemporaryDirectory(prefix='a2-3306-') as td:
        work = Path(td)
        sim, sp = work / 'sim', work / 'sp.bin'
        run('gcc', '-std=gnu99', '-O2', '-DVR_EMU_6502_STATIC', '-I', VR,
            '-o', sim, ROOT / 'os/maux/a2boot/test/sim.c', VR / 'vrEmu6502.c')
        run(MOS, '-mcpu=mos65c02', '-nostdlib', '-T',
            ROOT / 'os/maux/direct/test/sp.ld', '-o', sp,
            ROOT / 'os/maux/direct/test/sp.S')
        boot = work / 'boot.bin'
        boot.write_bytes(CARD.read_bytes()[:512])
        stage = work / 'stage'
        stage.mkdir()
        script = ''.join(
            'echo X%d > /dev/ttya0\n%s > /dev/ttya0 2>&1\n'
            'echo R%d=$? > /dev/ttya0\n' % (i, c[0], i)
            for i, c in enumerate(CASES))
        (stage / 'master.msh').write_text(script + 'sync\necho %s\n' % DONE)

        for label, with_unit2 in (('one unit', False), ('unit 2', True)):
            card = work / 'run.hdv'
            shutil.copyfile(CARD, card)
            run(A2M, 'populate', card, stage, '--dest', '/root/a3306',
                '--mode', '0755', '--exec-aux', '0x0800')
            ssc = work / 'serial.bin'
            ssc.unlink(missing_ok=True)
            cmd = [sim, boot, sp, card, '--mockingboard', '--settle',
                   '12000000', '--max', '600000000', '--ssc', ssc,
                   '--save', work / 'saved.hdv', '--dump', work / 'main.bin']
            if with_unit2:
                unit2 = work / 'unit2.hdv'
                shutil.copyfile(CARD, unit2)
                cmd += ['--unit2-rw', unit2]
            cmd += ['--on', 'a2e0$', 'msh /root/a3306/master.msh\r',
                    '--until', DONE]
            r = subprocess.run([str(a) for a in cmd], capture_output=True,
                               timeout=300)
            out = (r.stdout + r.stderr).decode('latin-1')
            raw = ssc.read_bytes() if ssc.exists() else b''
            text = bytes(b & 0x7f for b in raw).decode('ascii')
            text = text.replace('\r', '\n')
            pos = 0
            for i, (command, rc, want) in enumerate(CASES):
                seg = 'X%d\n%sR%d=%d\n' % (i, want, i, rc)
                at = text.find(seg, pos)
                ok = at >= 0
                print('%s [%s] %s' % ('ok  ' if ok else 'FAIL', label, command))
                if ok:
                    pos = at + len(seg)
                else:
                    failed += 1
            mainm = (work / 'main.bin').read_bytes()
            for tool in ('mount', 'umount'):
                at = units_addr(tool)
                ok = mainm[at:at + 3] != bytes((1, 0, 0))
                print('%s [%s] Main $%04X untouched by %s' %
                      ('ok  ' if ok else 'FAIL', label, at, tool))
                failed += not ok
            if DONE not in out:
                failed += 1
                state = [ln for ln in out.splitlines()
                         if ln.startswith('STATE ')]
                print('FAIL [%s] guest never finished; %s' %
                      (label, state[-1] if state else out[-500:]))
                print('  serial tail: %r' % text[-200:])
    print('A2-3306: %s' % ('FAIL (%d)' % failed if failed else 'PASS'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
