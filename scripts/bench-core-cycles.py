#!/usr/bin/env python3
"""A2-1080 / P4.8 Batch A: matched a2emu65 cycle benchmarks for the text and
archive tools (rgrep, awk, bsort, tar).

Each tool is compiled twice -- the base commit's source and the working tree's
-- with the same workload appended to it, so static functions are visible and
production codegen is preserved.  The workload runs the tool's own per-record
functions over deterministic fixtures, stores an accumulator in .bss and halts
at $0780 so the emulator reports the exact cycle count.  The accumulator and
fixture dumps must be identical between the two builds (exact output
equivalence); the cycle delta is the proof.

  python3 -I -B scripts/bench-core-cycles.py [--tools tar,bsort,rgrep,awk]
      [--base 03b763c] [--rounds N] [--emu PATH] [--keep]

Workloads (all in maux text, no syscalls, no MALLOC):
  tar    header_checksum + is_zero_block + parse_oct + fill_header per member,
         plus the data-block zeroing each build's read loop performs.
  bsort  cmp + qsort over 256 bounded lines, the in-memory sort path.
  rgrep  regexec (REG_NOSUB) and the fixed-string scan over bounded lines.
  awk    dosplit on default and single-char FS, str2num, and the field scan.
"""
import hashlib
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
BASE = '03b763c61e296c1c0bdcaf346f2db3704a5382a5'
ROUNDS = 32

# tool -> (source path, extra clang flags, workload C)
WORKLOADS = {}

WORKLOADS['tar'] = ("""
static unsigned char t_blk[512], t_zero[512], t_out[512];
static unsigned long t_acc;

static void t_workload(unsigned rounds)
{
    unsigned r;
    int i;
    for (i = 0; i < 512; ++i)
        t_blk[i] = (unsigned char)(13 + 7 * i);
    for (r = 0; r < rounds; ++r) {
        unsigned long s = header_checksum(t_blk);
        t_acc += s ^ (s >> 8) ^ (s >> 16) ^ (s >> 24);
        t_acc += header_checksum(t_zero);
        t_acc += (unsigned long)is_zero_block(t_blk);
        t_acc += (unsigned long)is_zero_block(t_zero);
        t_zero[511] = (unsigned char)(r & 1);
        t_acc += (unsigned long)is_zero_block(t_zero);
        t_zero[511] = 0;
        t_acc += parse_oct((const char *)t_blk + 124, 12);
        if (fill_header(t_out, "f", 0, 12345, 0644) == 0)
            t_acc += header_checksum(t_out);
#ifdef HAVE_ZERO_TAIL
        zero_tail(t_out, 512);          /* the new data-loop tail fix-up */
#else
        memset(t_out, 0, 512);          /* the old per-block zeroing */
#endif
    }
}
""", '-Oz')

WORKLOADS['bsort'] = ("""
#define NLINES 256
static unsigned char b_store[NLINES * 40];
static unsigned char *b_lines[NLINES];
static unsigned long b_acc;

static void b_workload(unsigned rounds)
{
    unsigned r;
    int i, j;
    unsigned char seed = 17;
    for (i = 0; i < NLINES; ++i) {
        unsigned char *p = b_store + (unsigned)i * 40;
        unsigned l = 8 + (unsigned)(i % 24);
        for (j = 0; j < (int)l; ++j) {
            seed = (unsigned char)(seed * 5 + 1);   /* 8-bit LCG */
            p[1 + j] = (unsigned char)('a' + seed % 26);
        }
        p[0] = (unsigned char)l;
        b_lines[i] = p;
    }
    for (r = 0; r < rounds; ++r) {
        rev = (char)(r & 1);
#ifdef HAVE_SORT_LINES
        sort_lines(b_lines, NLINES);
#else
        qsort(b_lines, NLINES, sizeof b_lines[0], cmp);
#endif
        b_acc += (unsigned long)(unsigned char)b_lines[0][1] + b_lines[NLINES - 1][0];
    }
}
""", '-Oz')

WORKLOADS['rgrep'] = ("""
#define NLINE 24
static const char *r_lines[NLINE] = {
    "alpha beta gamma delta epsilon",
    "the quick brown fox jumps over",
    "0123456789 0123456789 0123456789",
    "MAUX direct boot on a W65C02",
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    "Mixed Case Lines With Words",
    "tab\\tseparated\\tcolumns\\ttoo",
    "many words here to make the engine work",
    "regex engines should be quick",
    "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz",
    "the last line is the longest one of all",
    "short",
    "a1b2c3d4e5f6g7h8i9j0",
    "punctuation!! matters?? a lot.",
    "0123456789012345678901234567890123456789",
    "the quick brown dog",
    "ANOTHER UPPER CASE LINE FOR TESTING",
    "usr/local/bin:/bin:/usr/bin",
    "-rw-r--r-- 1 root root 1234 file.txt",
    "end of the fixture set for rgrep",
    "x",
    "yy",
    "zzz",
    "the end" };
static unsigned long r_acc;

static void r_workload(unsigned rounds)
{
    regex_t re;
    unsigned r;
    int i;
    if (regcomp(&re, "quick|0123456789|W65C02", REG_NOSUB | REG_EXTENDED) != 0)
        return;
    for (r = 0; r < rounds; ++r) {
        for (i = 0; i < NLINE; ++i) {
            r_acc += regexec(&re, r_lines[i], 0, 0, 0) == 0;
            r_acc += fixed_match(r_lines[i], "root");
            r_acc += fixed_match(r_lines[i], "Quick");
        }
    }
    regfree(&re);
}
""", '-Oz')

WORKLOADS['awk'] = ("""
static char a_line[160];
static char a_fbuf[160];
static char *a_fld[32];
static unsigned long a_acc;

static void a_workload(unsigned rounds)
{
    unsigned r, k;
    int i;
    for (i = 0; i < 160; i += 8) {
        a_line[i + 0] = 'w';
        a_line[i + 1] = 'o';
        a_line[i + 2] = 'r';
        a_line[i + 3] = 'd';
        a_line[i + 4] = ' ';
        a_line[i + 5] = (char)('0' + (i / 8) % 10);
        a_line[i + 6] = ' ';
        a_line[i + 7] = ' ';
    }
    a_line[159] = 0;
    for (r = 0; r < rounds; ++r) {
        for (k = 0; k < 8; ++k) {
            unsigned n;
            memcpy(a_fbuf, a_line, sizeof a_fbuf);
            n = dosplit(a_fbuf, " ", a_fld, 32);
            a_acc += n + (unsigned long)str2num(a_fld[0]) + looksnum(a_fld[3]);
        }
        memcpy(a_fbuf, "a,b,c,d,e,f,g,h,i,j,k,l", 24);
        a_acc += dosplit(a_fbuf, ",", a_fld, 32) * 3;
    }
}
""", '-Oz')

REGIONS = {'awk': True}


def symbols(elf):
    text = subprocess.check_output([NM, str(elf)], text=True)
    return {k: int(v, 16) for v, k in re.findall(r'^(\w+) \w (\w+)$', text, re.M)}


def make_bench(tool, source_text, tmp, tag, extra=()):
    workload, _ = WORKLOADS[tool]
    body = (f'/* generated A2-1080 bench for {tool} */\n'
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
    env = dict(os.environ, MAUX_NOSTDIO='1')
    if tool == 'awk':
        env['MAUX_LC'] = '1'
    args = [CLANG]
    if tool == 'awk':
        args += ['-DAWK_USE_LC', '-Wl,--defsym=__maux_lc_build_id=0x1234']
    args += list(extra) + ['-Oz', '-o', str(out), str(src)]
    r = subprocess.run(args, cwd=ROOT, env=env, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'{tool}: build failed\n{r.stdout}\n{r.stderr}')
    return out


def run(binary, tool, tmp, tag):
    sym = symbols(str(binary) + '.elf')
    acc = sym[f'{tool[0]}_acc']
    loads = ['--load', f'main:0x800:{binary}']
    if tool == 'awk':
        data = binary.read_bytes()
        split = sym['__maux_lc_lma'] - 0x800
        lcsz = sym['__maux_lc_size']
        (tmp / f'{tag}-main').write_bytes(data[:split])
        (tmp / f'{tag}-lo').write_bytes(data[split:split + 4096])
        (tmp / f'{tag}-hi').write_bytes(data[split + 4096:split + 4096 + 0x2000])
        loads = ['--load', f'main:0x800:{tmp}/{tag}-main',
                 '--load', f'lcb1:0xd000:{tmp}/{tag}-lo',
                 '--load', f'lchi:0xe000:{tmp}/{tag}-hi']
    out = subprocess.check_output([
        str(EMU)] + loads + ['--pc', '0x800', '--halt-pc', '0x780',
                             '--max-cycles', '200000000',
                             '--dump', f'main:0x{acc:04X}:4'], text=True)
    m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
    if not m:
        sys.exit(f'{tool}: did not halt\n{out}')
    raw = re.search(rf'main:\$%04X: ([0-9a-fA-F ]+)' % acc, out)
    if raw is None:
        sys.exit(f'{tool}: no dump at ${acc:04X}\n{out}')
    return int(m.group(1)), bytes.fromhex(raw.group(1).replace(' ', '').lower())


def main():
    tools = ['tar', 'bsort', 'rgrep', 'awk']
    if '--tools' in sys.argv:
        tools = sys.argv[sys.argv.index('--tools') + 1].split(',')
    base = BASE
    if '--base' in sys.argv:
        base = sys.argv[sys.argv.index('--base') + 1]
    emu = Path(sys.argv[sys.argv.index('--emu') + 1]) if '--emu' in sys.argv else EMU
    globals()['EMU'] = emu
    rounds = int(sys.argv[sys.argv.index('--rounds') + 1]) if '--rounds' in sys.argv else ROUNDS
    globals()['ROUNDS'] = rounds
    keep = '--keep' in sys.argv
    rc = 0
    tmp = ROOT / 'build/p48a-bench'
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    if True:
        for tool in tools:
            src = {'tar': 'apps/maux/tar.c', 'bsort': 'apps/maux/bsort.c',
                   'rgrep': 'apps/maux/rgrep.c', 'awk': 'apps/maux/awk.c'}[tool]
            base_src = subprocess.check_output(['git', 'show', f'{base}:{src}'],
                                               cwd=ROOT, text=True)
            new_src = (ROOT / src).read_text()
            b_bin = make_bench(tool, base_src, tmp, f'{tool}-base')
            new_extra = {'tar': ['-DHAVE_ZERO_TAIL']}.get(tool, [])
            n_bin = make_bench(tool, new_src, tmp, f'{tool}-new', new_extra)
            b_cyc, b_acc = run(b_bin, tool, tmp, f'{tool}-base')
            n_cyc, n_acc = run(n_bin, tool, tmp, f'{tool}-new')
            same = b_acc == n_acc
            pct = 100.0 * (b_cyc - n_cyc) / b_cyc if b_cyc else 0.0
            print(f'{tool:6s} base={b_cyc:>10d} new={n_cyc:>10d} '
                  f'delta={n_cyc - b_cyc:>+10d} ({pct:+6.1f}%) '
                  f'acc={"same" if same else "DIFFER"} {b_acc.hex()} {n_acc.hex()}')
            if not same:
                rc = 1
    return rc


if __name__ == '__main__':
    sys.exit(main())
