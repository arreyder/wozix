#!/usr/bin/env python3
"""A2-843: run df's operand routing on the real 65C02 code, in a2emu65.

df.s is assembled with a listing; PROCESSARG is called with one operand.
The kernel gate at $FF00 is a stub that scripts SYS_VSTATFS (one reply for
the mount point itself, one for every other path) and fails every other
call. The five places PROCESSARG can end are replaced by stubs that record
which one was reached; MKPATH, TRYMINIX, NAMESFIT, MNTSTATFS and the
routing between them are the built bytes.

usage: check-df-vfs.py [--tree maux-patched-dir]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ORG = 0x0800
SYS_VSTATFS = 34
NOVOL, NOFILE, EIO = 0x45, 0x46, 0x27
# result cells: end reached, VSTATFS calls
END, CALLS, SELF_RC, ROOT_RC = 0x0300, 0x0301, 0x0310, 0x0311
OPERAND, DRIVER, HALT = 0x0340, 0x0400, 0x040E
ENDS = {'MINIXROW': 1, 'PRINTSTATFS': 2, 'PRINTACCESS': 3, 'DOALL': 4,
        'PRINTROW': 5}


def stub_gate():
    """$FF00: Y = syscall, A/X = MSA block {pcount, path.w, out.w}.
    The path is MLI-shaped; a 10-byte one is the mount point."""
    code = bytearray()
    def emit(*b):
        code.extend(b)
    emit(0xC0, SYS_VSTATFS)             # cpy #SYS_VSTATFS
    emit(0xF0, 0x04)                    # beq statfs
    emit(0xA9, NOFILE, 0x38, 0x60)      # lda #$46 / sec / rts
    emit(0x85, 0x06, 0x86, 0x07)        # statfs: sta $06 / stx $07
    emit(0xEE, CALLS & 255, CALLS >> 8)
    emit(0xA0, 0x01, 0xB1, 0x06, 0x85, 0x08)    # path lo
    emit(0xC8, 0xB1, 0x06, 0x85, 0x09)          # path hi
    emit(0xA0, 0x00, 0xB1, 0x08)                # length byte
    emit(0xC9, 10, 0xF0, 0x05)          # cmp #10 / beq root
    emit(0xAD, SELF_RC & 255, SELF_RC >> 8, 0x80, 0x03)
    emit(0xAD, ROOT_RC & 255, ROOT_RC >> 8)     # root:
    emit(0xF0, 0x02, 0x38, 0x60)        # beq ok / sec / rts
    emit(0x18, 0x60)                    # ok: clc / rts
    return bytes(code)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--tree', default=os.path.join(
        ROOT, 'third_party/src/maux-patched'))
    a = ap.parse_args()
    emu = shutil.which('a2emu65')
    merlin = shutil.which('merlin32') or os.path.join(
        ROOT, 'toolchains/.install/maux-tools/bin/merlin32')
    if (not emu or not os.path.exists(merlin)
            or not os.path.exists(os.path.join(a.tree, 'src/bin/df.s'))):
        print('check-df-vfs: SKIP (needs a2emu65, merlin32 and a patched '
              'maux tree)')
        return 0

    with tempfile.TemporaryDirectory() as tmp:
        for d in ('src', 'inc'):
            shutil.copytree(os.path.join(a.tree, d), os.path.join(tmp, d))
        os.mkdir(os.path.join(tmp, 'build'))
        p = subprocess.run([merlin, '-v1', 'src/bin/df.s'], cwd=tmp,
                           capture_output=True, text=True)
        image = os.path.join(tmp, 'build/df.bin')
        listings = [os.path.join(dp, f) for dp, _, fs in os.walk(tmp)
                    for f in fs if f.endswith('df.bin_Output.txt')
                    or f == 'df_Output.txt']
        if not os.path.exists(image) or not listings:
            raise SystemExit('check-df-vfs: assembly failed:\n' + p.stdout)
        syms = {}
        for line in open(listings[0], errors='replace'):
            m = re.match(r'^\s*(\w+)\s*=\s*\$([0-9A-Fa-f]+)\s*$', line)
            if m:
                syms[m.group(1)] = int(m.group(2), 16)
            cols = line.split('|')
            if len(cols) >= 8:
                text = cols[7][1:]
                at = re.match(r'\s*00/([0-9A-F]{4})', cols[6])
                if at and text[:1] not in ('', ' ', '*') and text.split():
                    syms.setdefault(text.split()[0], int(at.group(1), 16))
        code = bytearray(open(image, 'rb').read())
        for name, tag in ENDS.items():      # lda #tag / sta END / rts
            off = syms[name] - ORG
            code[off:off + 6] = bytes([0xA9, tag, 0x8D, END & 255,
                                       END >> 8, 0x60])

        def blob(file, data):
            path = os.path.join(tmp, file)
            with open(path, 'wb') as f:
                f.write(bytes(data))
            return path

        def run(operand, self_rc, root_rc):
            proc = syms['PROCESSARG']
            ptr0 = syms.get('PTR0', 0xE0)
            drv = [0xA9, OPERAND & 255, 0x85, ptr0,
                   0xA9, OPERAND >> 8, 0x85, ptr0 + 1,
                   0x20, proc & 255, proc >> 8, 0x4C, HALT & 255, HALT >> 8]
            high = bytes(c | 0x80 for c in operand.encode()) + b'\0'
            r = subprocess.run([
                emu, '--lc-ram',
                '--load', f'main:0x{ORG:04X}:{blob("df", code)}',
                '--load', f'lchi:0xFF00:{blob("gate", stub_gate())}',
                '--load', f'main:0x{DRIVER:04X}:{blob("drv", drv)}',
                '--load', f'main:0x{OPERAND:04X}:{blob("arg", high)}',
                '--load', f'main:0x{END:04X}:{blob("res", [0, 0])}',
                '--load', f'main:0x{SELF_RC:04X}:'
                          f'{blob("rc", [self_rc, root_rc])}',
                '--pc', f'0x{DRIVER:04X}', '--halt-pc', f'0x{HALT:04X}',
                '--max-cycles', '100000', '--dump', f'main:0x{END:04X}:2'],
                capture_output=True, text=True)
            out = r.stdout + r.stderr
            m = re.search(r'(?i)\$0300:((?: +[0-9a-f]{2}\b)+)', out)
            if r.returncode or not m:
                raise SystemExit(f'check-df-vfs: a2emu65 failed:\n{out}')
            got = bytes.fromhex(m.group(1))
            return got[0], got[1]

        mx = '/mnt/MINIX/'
        cases = [
            # label, operand, reply(path), reply(mount), end, statfs calls
            ('existing file', mx + 'bin/sh', 0, 0, 'MINIXROW', 1),
            ('missing name -> mount row', mx + 'x', NOFILE, 0, 'MINIXROW', 2),
            ('missing 30-char name', mx + 'x' * 30, NOFILE, 0,
             'MINIXROW', 2),
            ('31-char name', mx + 'x' * 31, NOFILE, 0, 'PRINTACCESS', 1),
            ('harness overlong name', mx + 'x' * 52, NOFILE, 0,
             'PRINTACCESS', 1),
            ('long middle component', mx + 'y' * 31 + '/z', NOFILE, 0,
             'PRINTACCESS', 1),
            ('mount retry fails', mx + 'x', NOFILE, EIO, 'PRINTSTATFS', 2),
            ('other engine error', mx + 'x', EIO, 0, 'PRINTSTATFS', 1),
            ('/dev/tty', '/dev/tty', NOVOL, 0, 'PRINTACCESS', 1),
            ('/', '/', NOVOL, 0, 'DOALL', 1),
            ('/mnt', '/mnt', NOVOL, 0, 'DOALL', 1),
            ('/mnt/', '/mnt/', NOVOL, 0, 'DOALL', 1),
            ('/mn', '/mn', NOVOL, 0, 'PRINTACCESS', 1),
            ('/mntx', '/mntx', NOVOL, 0, 'PRINTACCESS', 1),
            ('/nope', '/nope', NOVOL, 0, 'PRINTACCESS', 1),
            ('ProDOS missing file', '/mnt/MAUX/x', NOVOL, 0,
             'PRINTACCESS', 1),
        ]
        bad = 0
        names = {v: k for k, v in ENDS.items()}
        for label, operand, self_rc, root_rc, want, calls in cases:
            end, n = run(operand, self_rc, root_rc)
            ok = (names.get(end), n) == (want, calls)
            bad += not ok
            print(f'  {"ok " if ok else "BAD"} {label}: '
                  f'{names.get(end, end)} after {n} statfs')
    print('check-df-vfs: ' + (f'FAIL ({bad})' if bad else
                              f'PASS ({len(cases)} cases)'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
