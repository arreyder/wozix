#!/usr/bin/env python3
"""A2-1696: matched a2emu65 cycle benchmarks for the seq and base64 tools.

Same shape as scripts/bench-core-cycles.py (A2-1080): each tool's source is
compiled twice -- the base commit's version and the working tree's -- with the
same workload appended, so the tool's own functions are callable and
production codegen is preserved.  The workload drives the tool's real code
path (seq through its argument parser and output loop, base64 through its
encode/decode loops) over deterministic fixtures.

The tool's I/O entry points are replaced with -D in the tool's own translation
unit, so no maux syscall is ever executed: every byte the tool emits lands in
a fixed .bss output buffer that is dumped and compared byte for byte between
the two builds, and the emitted byte count must match too.  The cycle delta is
the proof; the call counters (one per stub invocation) show how many guest
write/putchar calls each build makes.

  python3 -I -B scripts/bench-userland-cycles.py [--tools seq,base64]
      [--base 2ebd6c96] [--rounds N] [--keep]

The stubs are deliberately trivial (bounds check + store) so the measured
cycles are the tool's own code; a real maux write() costs several hundred
cycles more than the stub call, so the guest-side win is larger than the
stub-based delta (reported as the call-count drop).
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EMU = Path('~/wozix/tools/a2emu65')
NM = ROOT / 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm'
CLANG = 'sdk/maux/bin/mos-maux-clang'
BASE = '2ebd6c96'
ROUNDS = 16
OUT = 32768

WORKLOADS = {}

# ------------------------------------------------------------------ seq -----
WORKLOADS['seq'] = ("""
#include <unistd.h>

static volatile unsigned char s_out[%(out)d];
static unsigned long s_len, s_writes, s_ret;

/* capture the byte stream at the maux write() boundary; the tool's stdout
 * path stays real (ministdio putchar/fputs for the base build), so the
 * measured cycles include the actual stdio cost and s_writes counts the
 * guest write() calls each build makes */
ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = (const unsigned char *)p;
    size_t i;
    (void)fd;
    ++s_writes;
    for (i = 0; i < n; ++i) {
        if (s_len < sizeof s_out)
            s_out[s_len] = q[i];
        ++s_len;
    }
    return (ssize_t)n;
}

static char s_a0[] = "seq", s_a1[] = "1", s_a2[] = "100";
static char s_aw[] = "-w", s_am[] = "-s", s_ac[] = ",";
static char *s_v1[] = { s_a0, s_a1, s_a2, 0 };              /* seq 1 100 */
static char *s_v2[] = { s_a0, s_aw, s_a1, s_a2, 0 };        /* seq -w 1 100 */
static char *s_v3[] = { s_a0, s_am, s_ac, s_a1, s_a2, 0 };  /* seq -s , 1 100 */

static void s_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        s_ret += (unsigned long)seq_prod_main(3, s_v1);
        s_ret += (unsigned long)seq_prod_main(4, s_v2);
        s_ret += (unsigned long)seq_prod_main(5, s_v3);
    }
}
""" % {'out': OUT}, [])

# ------------------------------------------------------------- hexdump -----
WORKLOADS['hexdump'] = ("""
#include <unistd.h>

static volatile unsigned char h_out[%(out)d];
static unsigned char h_row[16];
static unsigned long h_len, h_writes, h_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = (const unsigned char *)p;
    size_t i;
    (void)fd;
    ++h_writes;
    for (i = 0; i < n; ++i) {
        if (h_len < sizeof h_out)
            h_out[h_len] = q[i];
        ++h_len;
    }
    return (ssize_t)n;
}

static const int h_modes[7] = { MODE_DEF, MODE_X, MODE_C, MODE_B,
                                MODE_CH, MODE_D, MODE_O };

static void h_workload(unsigned rounds)
{
    unsigned r, m, i;
    for (i = 0; i < sizeof h_row; ++i)
        h_row[i] = (unsigned char)(i * 19 + 3);
    h_row[0] = 0;
    h_row[1] = (unsigned char)'A';
    h_row[2] = 0x7F;
    h_row[3] = (unsigned char)'\\n';
    for (r = 0; r < rounds; ++r) {
        for (m = 0; m < 7; ++m) {
            mode = h_modes[m];
            print_row(0x1234UL + r, h_row, 16);
            print_row(0x2000UL + r, h_row, 5);   /* short row + padding */
        }
    }
    h_ret += (unsigned long)mode;
    rb_flush();   /* A2-1763: rows accumulate; base flushes per row, extra flush is a no-op there */
}
""" % {'out': OUT}, [])

# ------------------------------------------------------------------ tac -----
WORKLOADS['tac'] = ("""
#include <unistd.h>
#include <stdio.h>

static volatile unsigned char t_out[8192];
static unsigned char t_fix[2048];
static unsigned long t_len, t_fixlen, t_pos, t_writes, t_reads, t_ret;

static void t_capture(const unsigned char *q, size_t n)
{
    size_t i;
    ++t_writes;
    for (i = 0; i < n; ++i) {
        if (t_len < sizeof t_out)
            t_out[t_len] = q[i];
        ++t_len;
    }
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    t_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

size_t fwrite(const void *p, size_t sz, size_t nm, FILE *f)
{
    (void)f;
    t_capture((const unsigned char *)p, sz * nm);
    return nm;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    size_t i, avail;
    (void)fd;
    ++t_reads;
    if (t_pos >= t_fixlen)
        return 0;
    avail = (size_t)(t_fixlen - t_pos);
    if (n > avail)
        n = avail;
    for (i = 0; i < n; ++i)
        q[i] = t_fix[t_pos + i];
    t_pos += n;
    return (ssize_t)n;
}

static char t_a0[] = "tac";
static char *t_v1[] = { t_a0, 0 };

static void t_workload(unsigned rounds)
{
    unsigned r;
    unsigned long p;
    if (t_fixlen == 0) {
        unsigned int st = 22222u;
        unsigned room = 0;
        p = 0;
        while (p < sizeof t_fix - 2) {
            unsigned char c;
            st = st * 1103515245u + 12345u;
            c = (unsigned char)('a' + (unsigned char)(st >> 16) % 26u);
            if (room == 0) {
                room = 4u + (unsigned char)(st >> 8) % 17u;
                t_fix[p++] = '\\n';
                continue;
            }
            --room;
            if ((st & 0x3FFu) == 0x2A1u)
                c = '\\r';
            if ((st & 0x7FFu) == 0x155u)
                c = 0xE1;
            t_fix[p++] = c;
        }
        t_fixlen = p;   /* last line lacks a trailing newline */
    }
    for (r = 0; r < rounds; ++r) {
        t_pos = 0;
        t_ret += (unsigned long)tac_prod_main(1, t_v1);
    }
}
""", [])

DUMP = {'seq': ['s_len', 's_writes', 's_ret', 's_out'],
        'hexdump': ['h_len', 'h_writes', 'h_ret', 'h_out'],
        'tac': ['t_len', 't_writes', 't_ret', 't_out']}
DUMP_SIZE = {'s_out': OUT, 'h_out': OUT, 't_out': 8192}


def symbols(elf):
    text = subprocess.check_output([NM, str(elf)], text=True)
    return {k: int(v, 16) for v, k in re.findall(r'^(\w+) \w (\w+)$', text, re.M)}


def make_bench(tool, source_text, tmp, tag, extra=()):
    workload, flags = WORKLOADS[tool]
    body = (f'/* generated A2-1696 bench for {tool} */\n'
            f'#define main {tool}_prod_main\n'
            f'{source_text}\n'
            f'#undef main\n'
            f'{workload}\n'
            f'int main(void)\n{{\n'
            f'    {tool[0]}_workload({ROUNDS});\n'
            f'    __asm__ volatile("jmp $0780");\n'
            f'    return 0;\n}}\n')
    src = tmp / f'{tag}.c'
    src.write_text(body)
    out = tmp / f'{tag}.bin'
    args = ([CLANG] + list(flags) + list(extra) +
            ['-I', 'apps/maux', '-Wl,--allow-multiple-definition',
             '-Oz', '-o', str(out), str(src)])
    r = subprocess.run(args, cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'{tool}: build failed\n{r.stdout}\n{r.stderr}')
    return out


def run(binary, tool, tmp):
    sym = symbols(str(binary) + '.elf')
    args = []
    for name in DUMP[tool]:
        args += ['--dump', f'main:0x{sym[name]:04X}:{DUMP_SIZE.get(name, 4)}']
    out = subprocess.check_output([
        str(EMU), '--load', f'main:0x800:{binary}', '--pc', '0x800',
        '--halt-pc', '0x780', '--max-cycles', '2000000000'] + args, text=True)
    m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
    if not m:
        sys.exit(f'{tool}: did not halt\n{out}')
    vals = []
    for name in DUMP[tool]:
        raw = re.search(rf'main:\$%04X: ([0-9a-fA-F ]+)' % sym[name], out)
        if raw is None:
            sys.exit(f'{tool}: no dump for {name}\n{out}')
        vals.append(bytes.fromhex(raw.group(1).replace(' ', '')))
    return int(m.group(1)), vals


def main():
    tools = ['seq', 'hexdump', 'tac']
    if '--tools' in sys.argv:
        tools = sys.argv[sys.argv.index('--tools') + 1].split(',')
    base = sys.argv[sys.argv.index('--base') + 1] if '--base' in sys.argv else BASE
    global ROUNDS
    if '--rounds' in sys.argv:
        ROUNDS = int(sys.argv[sys.argv.index('--rounds') + 1])
    keep = '--keep' in sys.argv
    tmp = ROOT / 'build/a21696-bench'
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    rc = 0
    for tool in tools:
        src = f'apps/maux/{tool}.c'
        base_src = subprocess.check_output(['git', 'show', f'{base}:{src}'],
                                           cwd=ROOT, text=True)
        new_src = (ROOT / src).read_text()
        b_bin = make_bench(tool, base_src, tmp, f'{tool}-base')
        n_bin = make_bench(tool, new_src, tmp, f'{tool}-new')
        b_cyc, b_v = run(b_bin, tool, tmp)
        n_cyc, n_v = run(n_bin, tool, tmp)
        names = DUMP[tool]
        # the emitted bytes (last dump) and the counters that describe the
        # stream (length, return values) must match; the call counter may
        # differ (that is the point of the exercise)
        br = dict(zip(names, b_v))
        nr = dict(zip(names, n_v))
        same = all(br[k] == nr[k] for k in names
                   if k not in ('s_writes', 'h_writes', 't_writes'))
        pct = 100.0 * (b_cyc - n_cyc) / b_cyc if b_cyc else 0.0
        print(f'{tool:7s} base={b_cyc:>12d} new={n_cyc:>12d} '
              f'delta={n_cyc - b_cyc:>+12d} ({pct:+6.1f}%) '
              f'output={"same" if same else "DIFFER"}')
        for k in names:
            if DUMP_SIZE.get(k):
                print(f'        {k:8s} {len(br[k])} B, '
                      f'{"same" if br[k] == nr[k] else "DIFFER"}')
            else:
                print(f'        {k:8s} base={int.from_bytes(br[k], "little"):>12d} '
                      f'new={int.from_bytes(nr[k], "little"):>12d}')
        if not same:
            rc = 1
    if not keep:
        shutil.rmtree(tmp, ignore_errors=True)
    return rc


if __name__ == '__main__':
    sys.exit(main())
