#!/usr/bin/env python3
"""A2-1846: guest-faithful offline probe for the sbase grep port.

Builds the real build/ports/sbase/src/grep.c (linked against libutil.a) with a
minimal maux VFS syscall layer, pins the malloc heap to the size the guest
actually has (grep.bin's __stack - __heap_start - 2 KiB soft-stack reserve via
__set_heap_limit) and runs one case per a2emu65 invocation.  The default
regex engine is the worktree sdk/maux/common/regex.c; --regex PATH links a
different one (e.g. the pre-fix revision) so the probe can show the failure it
fixes.

Reads to EOF return 0 (a real file), which is what the guest tmpfs does; the
LLVM-MOS stdio-full fgetc EBADF-on-_FEOF trap and the regcomp heap ceiling
both reproduce under this model.
"""
import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
EMU = '~/wozix/tools/a2emu65'
NM = ROOT / 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm'
CLANG = 'sdk/maux/bin/mos-maux-clang'
LIBUTIL = ROOT / 'build/ports/sbase/libutil.a'
GREP_ELF = ROOT / 'build/bin/ports/grep.bin.elf'
OUT = ROOT / 'build/a21846-probe'

FIXTURE = b"alpha\nbeta\ngamma\n"

CASES = [
    ("basic",   ["grep", "alpha", "/root/x1"],                 ["/root/x1"], FIXTURE),
    ("-i",      ["grep", "-i", "ALPHA", "/root/x1"],           ["/root/x1"], FIXTURE),
    ("-v",      ["grep", "-v", "alpha", "/root/x1"],           ["/root/x1"], FIXTURE),
    ("-n",      ["grep", "-n", "beta", "/root/x1"],            ["/root/x1"], FIXTURE),
    ("-c",      ["grep", "-c", "a", "/root/x1"],               ["/root/x1"], FIXTURE),
    ("-l",      ["grep", "-l", "alpha", "/root/x1"],           ["/root/x1"], FIXTURE),
    ("-F",      ["grep", "-F", "alpha", "/root/x1"],           ["/root/x1"], FIXTURE),
    ("-E",      ["grep", "-E", "a(.)a", "/root/x1"],           ["/root/x1"], FIXTURE),
    ("-f1",     ["grep", "-f", "/root/p1", "/root/x1"],        ["/root/x1", "/root/p1"], FIXTURE, b"alpha\n"),
    ("-f2",     ["grep", "-f", "/root/p1", "/root/x1"],        ["/root/x1", "/root/p1"], FIXTURE, b"alpha\nbeta\n"),
    ("-f3",     ["grep", "-f", "/root/p1", "/root/x1"],        ["/root/x1", "/root/p1"], FIXTURE, b"alpha\nbeta\ngamma\n"),
]

WORKLOAD = r"""
/* ---- minimal maux VFS + harness (A2-1846, test-only) ---- */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef O_WRONLY
#define O_WRONLY 1
#endif
size_t __set_heap_limit(size_t);
volatile unsigned long g_rc, g_open, g_read, g_write, g_close, g_unlink;
static volatile char g_out[512]; static volatile unsigned g_outn;
static volatile char g_err[256]; static volatile unsigned g_errn;

/* file table: fd 4+ maps to a fixture blob */
#define NF 4
static const char *fname[NF] = { %(fnames)s };
static const unsigned char *fdata[NF] = { %(fptrs)s };
static const unsigned flen[NF] = { %(flens)s };
static unsigned fpos[NF];

/* fmemopen tmpfile (single stream) */
static char tpath[40]; static unsigned char tdata[256]; static unsigned tlen, tpos;

int open(const char *path, int flags, ...)
{
    unsigned i;
    ++g_open;
    if (!strncmp(path, "/tmp/", 5)) {
        unsigned j;
        for (j = 0; j < sizeof tpath - 1 && path[j]; ++j) tpath[j] = path[j];
        tpath[j] = 0;
        if (flags & O_WRONLY) { tlen = 0; tpos = 0; }
        else tpos = 0;
        return 3;
    }
    for (i = 0; i < NF; ++i)
        if (!strcmp(path, fname[i])) { fpos[i] = 0; return 4 + (int)i; }
    return -1;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *src; unsigned len, *pos, i;
    ++g_read;
    if (fd == 3) { src = tdata; len = tlen; pos = &tpos; }
    else if (fd >= 4 && fd < 4 + NF) { src = fdata[fd - 4]; len = flen[fd - 4]; pos = &fpos[fd - 4]; }
    else return 0;
    if (*pos >= len) return 0;                 /* EOF: a real file returns 0 */
    if (n > len - *pos) n = len - *pos;
    for (i = 0; i < n; ++i) ((unsigned char *)p)[i] = src[*pos + i];
    *pos += n;
    return (ssize_t)n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    ++g_write;
    if (fd == 1) { unsigned i; for (i = 0; i < n && g_outn < sizeof g_out - 1; ++i) g_out[g_outn++] = ((const char *)p)[i]; return n; }
    if (fd == 2) { unsigned i; for (i = 0; i < n && g_errn < sizeof g_err - 1; ++i) g_err[g_errn++] = ((const char *)p)[i]; return n; }
    if (fd == 3) { unsigned i; for (i = 0; i < n && tlen < sizeof tdata; ++i) tdata[tlen++] = ((const unsigned char *)p)[i]; return n; }
    return n;
}

int close(int fd) { ++g_close; return 0; }
int unlink(const char *p) { ++g_unlink; return 0; }
off_t lseek(int fd, off_t off, int whence)
{
    if (fd == 3) { if (!whence) tpos = (unsigned)off; else if (whence == 2) tpos = tlen + (unsigned)off; return tpos; }
    if (fd >= 4 && fd < 4 + NF) { unsigned i = fd - 4; if (!whence) fpos[i] = (unsigned)off; else if (whence == 2) fpos[i] = flen[i] + (unsigned)off; return fpos[i]; }
    return -1;
}
int getpid(void) { return 42; }
void exit(int code) { fflush(0); g_rc = code; __asm__ volatile("jmp $0780"); }
void _exit(int code) { g_rc = 2000u + (unsigned)code; __asm__ volatile("jmp $0780"); }

int main(void)
{
    static char *argv[] = { %(argv)s, 0 };
    g_rc = 0;
    __set_heap_limit(%(heap)d);
    g_rc = 100u + (unsigned)grep_prod_main(%(argc)d, argv);
    fflush(0);
    __asm__ volatile("jmp $0780");
    return 0;
}
"""


def grep_heap_limit():
    """grep.bin's guest heap: $BF00 - 2 KiB soft-stack reserve - __heap_start."""
    out = subprocess.check_output([str(NM), str(GREP_ELF)], text=True)
    sym = {}
    for line in out.splitlines():
        f = line.split()
        if len(f) == 3:
            sym[f[2]] = int(f[0], 16)
    return sym['__stack'] - 0x400 - sym['__heap_start']


def build(tag, argv, files, blobs, regex, heap):
    names, ptrs, lens = [], [], []
    decls = []
    for i, name in enumerate(files):
        blob = blobs[i] if i < len(blobs) else b''
        arr = f'fx{i}'
        decls.append('static const unsigned char %s[%d] = {%s};'
                     % (arr, max(len(blob), 1), ','.join(str(b) for b in blob) or '0'))
        names.append('"%s"' % name)
        ptrs.append(arr)
        lens.append(str(len(blob)))
    src = (ROOT / 'build/ports/sbase/src/grep.c').read_text()
    body = ('/* generated A2-1846 probe */\n#define main grep_prod_main\n'
            + src + '\n#undef main\n')
    body += ''.join(decls) + '\n'
    wl = WORKLOAD % {
        'fnames': ', '.join(names), 'fptrs': ', '.join(ptrs), 'flens': ', '.join(lens),
        'argv': ', '.join('"%s"' % a for a in argv), 'argc': len(argv), 'heap': heap,
    }
    c = OUT / (tag + '.c')
    c.write_text(body + wl)
    out = OUT / (tag + '.bin')
    cmd = [CLANG, '-Os', '-iquote', 'build/ports/sbase/src', '-I', 'build/ports/sbase/src',
           '-Wl,--allow-multiple-definition', '-o', str(out), str(c), str(LIBUTIL)]
    if regex is not None:
        cmd.append(str(regex))
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'{tag}: build failed\n{r.stdout}\n{r.stderr}')
    return out


def symbols(path):
    out = subprocess.check_output([str(NM), str(path)], text=True)
    sym = {}
    for line in out.splitlines():
        f = line.split()
        if len(f) == 3:
            sym[f[2]] = int(f[0], 16)
    return sym


def run(binary):
    sym = symbols(str(binary) + '.elf')
    args = []
    for name in ('g_rc', 'g_open', 'g_read', 'g_write', 'g_close', 'g_unlink',
                 'g_outn', 'g_errn'):
        args += ['--dump', f'main:0x{sym[name]:04X}:4']
    args += ['--dump', f'main:0x{sym["g_out"]:04X}:128',
             '--dump', f'main:0x{sym["g_err"]:04X}:128',
             '--dump', f'main:0x{sym["tdata"]:04X}:32',
             '--dump', f'main:0x{sym["tlen"]:04X}:2']
    out = subprocess.check_output(
        [EMU, '--load', f'main:0x800:{binary}', '--pc', '0x800',
         '--halt-pc', '0x780', '--max-cycles', '300000000'] + args, text=True)
    if not re.search(r'HALT=HALT_PC', out):
        return None, '', ''
    def val(name):
        raw = re.search(rf'main:\$%04X: ([0-9a-fA-F ]+)' % sym[name], out)
        return int.from_bytes(bytes.fromhex(raw.group(1).replace(' ', '')), 'little')
    def mem(name, n=128):
        raw = re.search(rf'main:\$%04X: ([0-9a-fA-F ]+)' % sym[name], out)
        b = bytes.fromhex(raw.group(1).replace(' ', ''))[:n]
        return ''.join(chr(c) if 32 <= c < 127 else ('|' if c == 10 else '.') for c in b).rstrip('.')
    return val('g_rc'), mem('g_out'), mem('g_err'), mem('tdata', 16), val('tlen')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--regex', default=None, help='alternate regex.c to link (pre-fix revision)')
    ap.add_argument('--tag', default='fixed')
    a = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    heap = grep_heap_limit()
    print(f'guest heap limit = {heap} B (grep.bin $BF00 - 0x400 - __heap_start)')
    regex = pathlib.Path(a.regex) if a.regex else None
    if regex:
        print(f'regex engine     = {regex}')
    else:
        print('regex engine     = sdk/maux/common/regex.c (worktree)')
    fails = 0
    for case in CASES:
        name, argv, files = case[0], case[1], case[2]
        fixture = case[3]
        blobs = [fixture if f == '/root/x1' else b'' for f in files]
        for extra in case[4:]:
            blobs = [extra if f == '/root/p1' else b for f, b in zip(files, blobs)]
        b = build(f'{a.tag}-{name}', argv, files, blobs, regex, heap)
        rc, out, err, tmp, tlen = run(b)
        ok = rc == 0 and err == ''
        if not ok:
            fails += 1
        print(f'  {name:7s} rc={rc} out=[{out}] err=[{err}] tmp=[{tmp}] tlen={tlen}  {"ok" if ok else "FAIL"}')
    print(f'{a.tag}: {len(CASES) - fails}/{len(CASES)} cases rc=0 with no stderr')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
