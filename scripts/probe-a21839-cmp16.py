#!/usr/bin/env python3
"""A2-1839 a2emu65 probe: cmp's 16-bit byte-counter wrap, base vs fix.

`__SIZEOF_SIZE_T__` is 2 on maux, so the pre-fix revision (`a2b1b161`)
wrapped its `size_t pos` at 65,536 and reported a bogus offset for any
difference past byte 65,535; the A2-1839 fix widens `pos`/`line` to
`unsigned long`.  The host differential cannot see this (host `size_t` is
64-bit), and a 66 KB per-byte run over the guest kernel is too slow for the
MAME smoke window, so this probe runs both revisions on a2emu65 with the
same in-RAM 66,000-byte fixture pair differing only in the last byte:

  new : f1 f2 differ: byte 66000, line 1
  base: f1 f2 differ: byte 464, line 1        (66000 mod 65536)

  python3 -I -B scripts/probe-a21839-cmp16.py [--keep]

Exit 0 only if both messages match exactly.  The probe is deterministic
(no syscalls: read/write/open/close are the driver's stubs).
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EMU = Path('~/wozix/tools/a2emu65')
NM = ROOT / 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm'
CLANG = 'sdk/maux/bin/mos-maux-clang'
BASE = 'a2b1b161'
N = 66000

DRIVER = r'''
#include <unistd.h>

#define N 66000

/* the maux address space cannot hold two 66 KB fixtures, so the read stub
 * generates them procedurally: all 'a', the last byte per side different. */
static volatile unsigned char d_obuf[256];
static volatile unsigned long d_olen;
static unsigned long d_oa, d_ob;

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    unsigned long *off = (fd == 3) ? &d_oa : &d_ob;
    unsigned char last = (fd == 3) ? 'b' : 'c';
    unsigned long i, pos;

    if (*off >= N)
        return 0;
    if ((unsigned long)n > N - *off)
        n = (size_t)(N - *off);
    for (i = 0; i < n; i++) {
        pos = *off + i;
        q[i] = (pos == N - 1) ? last : 'a';
    }
    *off += n;
    return (ssize_t)n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = (const unsigned char *)p;
    unsigned long i;

    if (fd != 1)
        return (ssize_t)n;
    for (i = 0; i < n && d_olen < sizeof d_obuf; i++)
        d_obuf[d_olen++] = q[i];
    return (ssize_t)n;
}

int open(const char *path, int flags, ...)
{
    (void)flags;
    return (path[1] == '2') ? 4 : 3;
}
int close(int fd) { (void)fd; return 0; }

static char *v[] = { "cmp", "f1", "f2", 0 };

int main(void)
{
    int rc;

    d_oa = d_ob = 0;
    d_olen = 0;
    rc = cmp_prod_main(3, v);
    if (d_olen == 0 && rc >= 0 && rc < 10)
        d_obuf[d_olen++] = (unsigned char)('0' + rc);
    __asm__ volatile("jmp $0780");
    return 0;
}
'''
EXPECT = {
    'new': b'f1 f2 differ: byte 66000, line 1\n',
    'base': b'f1 f2 differ: byte 464, line 1\n',
}


def symbols(elf):
    text = subprocess.check_output([NM, str(elf)], text=True)
    return {k: int(v, 16) for v, k in re.findall(r'^(\w+) \w (\w+)$', text, re.M)}


def build(source_text, tag, tmp):
    body = ('#define main cmp_prod_main\n' + source_text + '#undef main\n'
            + DRIVER)
    src = tmp / f'{tag}.c'
    src.write_text(body)
    out = tmp / f'{tag}.bin'
    r = subprocess.run([CLANG, '-Oz', '-I', 'apps/maux',
                        '-Wl,--allow-multiple-definition', '-o', str(out),
                        str(src)], cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'{tag}: build failed\n{r.stdout}\n{r.stderr}')
    return out


def run(binary):
    sym = symbols(str(binary) + '.elf')
    out = subprocess.check_output([
        str(EMU), '--load', f'main:0x800:{binary}', '--pc', '0x800',
        '--halt-pc', '0x780', '--max-cycles', '2000000000',
        '--dump', f'main:0x{sym["d_obuf"]:04X}:256',
        '--dump', f'main:0x{sym["d_olen"]:04X}:4'], text=True)
    m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
    if not m:
        sys.exit(f'did not halt\n{out}')
    ob = re.search(r'main:\$%04X: ([0-9a-fA-F ]+)' % sym['d_obuf'], out)
    ln = re.search(r'main:\$%04X: ([0-9a-fA-F ]+)' % sym['d_olen'], out)
    raw = bytes.fromhex(ob.group(1).replace(' ', ''))
    n = int.from_bytes(bytes.fromhex(ln.group(1).replace(' ', '')), 'little')
    return int(m.group(1)), raw[:n]


def main():
    keep = '--keep' in sys.argv
    tmp = Path(tempfile.mkdtemp(prefix='a21839-cmp16-'))
    try:
        new_src = (ROOT / 'apps/maux/cmp.c').read_text()
        base_src = subprocess.check_output(
            ['git', 'show', f'{BASE}:apps/maux/cmp.c'], cwd=ROOT, text=True)
        ok = True
        for tag, src in (('new', new_src), ('base', base_src)):
            cyc, msg = run(build(src, tag, tmp))
            good = msg == EXPECT[tag]
            ok = ok and good
            print(f'{tag:4s} cycles={cyc:>10d} got={msg!r} '
                  f'{"OK" if good else "MISMATCH"}')
    finally:
        if keep:
            print(f'kept: {tmp}')
    if ok:
        print('probe-a21839-cmp16: PASS (new reports byte 66000, '
              'base wraps to 464)')
        return 0
    print('probe-a21839-cmp16: FAIL', file=sys.stderr)
    return 1


if __name__ == '__main__':
    sys.exit(main())
