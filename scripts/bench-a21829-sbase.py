#!/usr/bin/env python3
"""A2-1829: matched a2emu65 cycle benchmark for the new sbase `grep` port.

The sbase `grep` source is compiled twice with the same workload appended --
the pristine upstream `third_party/src/sbase/grep.c` (the base leg) and the
patched port source `build/ports/sbase/src/grep.c` (the new leg) -- so the
tool's own static functions are callable and production codegen is preserved.

The workload replaces the maux `read`/`write` syscalls with fixed-buffer
stubs (the rgrep/`bench-userland-cycles.py` pattern): a deterministic
LF-terminated fixture is fed through the tool's real `grep()` line loop and
the emitted bytes are counted.  The fixture uses LF line endings only, so the
new leg's fd>=3 text decode is a no-op and the two builds must produce the
same `g_ret`/`g_reads`/`g_writes`; the cycle difference is then the cost of
the decode pass alone (the correctness change the port needs).

  python3 -I -B scripts/bench-a21829-sbase.py [--rounds N]
"""
import pathlib
import re
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
EMU = '~/wozix/tools/a2emu65'
NM = ROOT / 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm'
CLANG = 'sdk/maux/bin/mos-maux-clang'
LIBUTIL = ROOT / 'build/ports/sbase/libutil.a'
ROUNDS = 8

WORKLOAD = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_fix[8192];
static unsigned long g_fixlen, g_pos, g_reads, g_writes, g_ret;

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    size_t avail;
    (void)fd;
    ++g_reads;
    if (g_pos >= g_fixlen)
        return 0;
    avail = (size_t)(g_fixlen - g_pos);
    if (n > avail)
        n = avail;
    memcpy(q, g_fix + g_pos, n);
    g_pos += n;
    return (ssize_t)n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd; (void)p;
    ++g_writes;
    return (ssize_t)n;
}

static void g_workload(unsigned rounds)
{
    unsigned r, j, line = 0;
    unsigned long p = 0;
    unsigned long st = 424243UL;

    if (!g_fixlen) {
        while (p < sizeof g_fix - 64) {
            unsigned ll = 16u + (unsigned char)(st >> 8) % 40u;
            st = st * 1103515245u + 12345u;
            if (line % 5 == 2) {
                const char *w = "a needle in hay ";
                for (j = 0; w[j]; ++j)
                    g_fix[p++] = w[j];
            }
            for (j = 0; j < ll; ++j) {
                st = st * 1103515245u + 12345u;
                g_fix[p++] = (char)('a' + (unsigned char)(st >> 16) % 26u);
            }
            g_fix[p++] = '\n';
            ++line;
        }
        g_fixlen = p;
    }
    {
        struct pattern *pn;
        addpattern("needle");
        SLIST_FOREACH(pn, &phead, entry)
            eregcomp(&pn->preg, pn->pattern, REG_NOSUB);
    }
    for (r = 0; r < rounds; ++r) {
        g_pos = 0;
        clearerr(stdin);
        g_ret += (unsigned long)(grep(stdin, "-") == 0);
    }
}
"""


def symbols(path):
    out = subprocess.check_output([str(NM), path], text=True)
    sym = {}
    for line in out.splitlines():
        f = line.split()
        if len(f) == 3:
            sym[f[2]] = int(f[0], 16)
    return sym


def build(src, iquote, out, tmp, tag):
    body = ('/* generated A2-1829 sbase bench */\n'
            '#define main grep_prod_main\n'
            + pathlib.Path(src).read_text()
            + '\n#undef main\n' + WORKLOAD
            + '\nint main(void)\n{\n    g_workload(%d);\n'
              '    __asm__ volatile("jmp $0780");\n    return 0;\n}\n' % ROUNDS)
    c = tmp / (tag + '.c')
    c.write_text(body)
    r = subprocess.run(
        [CLANG, '-Oz', '-iquote', iquote, '-I', 'build/ports/sbase/src',
         '-Wl,--allow-multiple-definition', '-o', str(out), str(c),
         str(LIBUTIL)],
        cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'{tag}: build failed\n{r.stdout}\n{r.stderr}')
    return out


def run(binary):
    sym = symbols(str(binary) + '.elf')
    args = []
    for name in ('g_ret', 'g_reads', 'g_writes'):
        args += ['--dump', f'main:0x{sym[name]:04X}:4']
    out = subprocess.check_output(
        [EMU, '--load', f'main:0x800:{binary}', '--pc', '0x800',
         '--halt-pc', '0x780', '--max-cycles', '2000000000'] + args,
        text=True)
    m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
    if not m:
        sys.exit(f'did not halt\n{out}')
    vals = []
    for name in ('g_ret', 'g_reads', 'g_writes'):
        raw = re.search(rf'main:\$%04X: ([0-9a-fA-F ]+)' % sym[name], out)
        if raw is None:
            sys.exit(f'no dump for {name}\n{out}')
        vals.append(int.from_bytes(
            bytes.fromhex(raw.group(1).replace(' ', '')), 'little'))
    return int(m.group(1)), vals


def main():
    global ROUNDS
    if '--rounds' in sys.argv:
        ROUNDS = int(sys.argv[sys.argv.index('--rounds') + 1])
    tmp = ROOT / 'build/a21829-bench'
    shutil.rmtree(tmp, ignore_errors=True)
    tmp.mkdir(parents=True)
    base_bin = build(ROOT / 'third_party/src/sbase/grep.c',
                     str(ROOT / 'third_party/src/sbase'), tmp / 'grep-base.bin',
                     tmp, 'grep-base')
    new_bin = build(ROOT / 'build/ports/sbase/src/grep.c',
                    str(ROOT / 'build/ports/sbase/src'), tmp / 'grep-new.bin',
                    tmp, 'grep-new')
    b_cyc, b_v = run(base_bin)
    n_cyc, n_v = run(new_bin)
    same = b_v == n_v
    pct = 100.0 * (b_cyc - n_cyc) / b_cyc if b_cyc else 0.0
    print(f'grep    base={b_cyc:>12d} new={n_cyc:>12d} '
          f'delta={n_cyc - b_cyc:>+12d} ({pct:+6.2f}%) '
          f'output={"same" if same else "DIFFER"}')
    print(f'        g_ret={b_v[0]}/{n_v[0]} g_reads={b_v[1]}/{n_v[1]} '
          f'g_writes={b_v[2]}/{n_v[2]}')
    for tag in ('grep-base', 'grep-new'):
        print(f'        {tag}.bin = {(tmp / (tag + ".bin")).stat().st_size} B')
    shutil.rmtree(tmp, ignore_errors=True)
    return 0 if same else 1


if __name__ == '__main__':
    sys.exit(main())
