#!/usr/bin/env python3
"""A2-1944 (F10): model msh's script slurp against the guarded heap (HOST).

Guest msh hung/died on staged scripts > ~2048 B.  slurp_fd() grows an SB by
one read() chunk at a time; sb_n allocates old+chunk+33 before freeing old,
and the guarded allocator (MSH-ALLOC-BEGIN..END) coalesces only backward, so
the bump frontier creeps up ~3x the script size and xmalloc OOMs.

This extracts the allocator text verbatim from apps/maux/msh.c, the read
chunk from slurp_fd and the heap window from build/bin/maux-llvm/msh.map
(when built; else 9670 B, the A2-1944 window), replays the slurp, and asserts:
  - a 2,500 B script slurps with an empty heap and with 1,000 B live;
  - A2-1959: the dogfood SLURP_CAP (scripts/test-os-dogfood.sh, 3000 B)
    slurps (green at cap, empty heap) and the documented ~3.4 KB ceiling
    holds: largest slurp is within 3200..3500 B, a 3500 B script OOMs (red
    just above), and the cap keeps >=256 B margin below the ceiling.
    F10 is mitigated, not fixed; a full fix needs the owner-gated
    LC-past-$BE00 or libmaux option.

    python3 -I -B scripts/check-a21944-slurp-heap.py [--msh-c PATH]
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
src_path = os.path.join(ROOT, 'apps/maux/msh.c')
if len(sys.argv) > 2 and sys.argv[1] == '--msh-c':
    src_path = sys.argv[2]
src = open(src_path).read()
alloc = src[src.index('/* MSH-ALLOC-BEGIN */'):src.index('/* MSH-ALLOC-END */')]
alloc = alloc.replace('extern unsigned char __heap_start[];', '').replace('extern unsigned char __stack[];', '')
for f in ('malloc', 'free', 'realloc', 'calloc'):
    alloc = re.sub(r'\b%s\b' % f, 'm_' + f, alloc)
slurp = src[src.index('static NOINLINE char *slurp_fd'):]
chunk = int(re.search(r'read\(fd, fbuf, (\d+)\)', slurp).group(1))
grow = re.search(r'u16 nc = \(u16\)\((.*?)\);', src).group(1)
grow = grow.replace('b->n', 'n').replace(' n + ', ' k + ').replace('(n + n', '(n + k')
window = 9670
cap = 3000
df = os.path.join(ROOT, 'scripts/test-os-dogfood.sh')
if os.path.exists(df):
    cap = int(re.search(r'^SLURP_CAP=(\d+)', open(df).read(), re.M).group(1))
mp = os.path.join(ROOT, 'build/bin/maux-llvm/msh.map')
if os.path.exists(mp):
    m = open(mp).read()
    hs = re.search(r'([0-9a-f]+)\s+[0-9a-f]+\s+0\s+1\s+__heap_start = ', m)
    st = re.search(r'__stack = 0x([0-9a-f]+)', m)
    if hs and st:
        window = int(st.group(1), 16) - 0x100 - int(hs.group(1), 16)

prog = r'''#include <stdio.h>
#include <string.h>
#include <stdlib.h>
void m_free(void *);
static unsigned char buf[@W@ + 0x100];
#define __heap_start buf
#define __stack (buf + @W@ + 0x100)
@ALLOC@
static int slurp(unsigned size, unsigned pre) {
    char *d = 0; unsigned n = 0, c = 0;
    msh_heap_cur = msh_free_head = 0;
    if (pre && !m_malloc(pre)) return 0;
    while (n < size) {
        unsigned k = size - n < @C@ ? size - n : @C@;
        if (n + k + 1 > c) {
            unsigned nc = (unsigned)(n + k + 33); char *nd = m_malloc(nc);
            if (!nd) return 0;
            if (d) { memcpy(nd, d, n); m_free(d); }
            d = nd; c = nc;
        }
        n += k;
    }
    return 1;
}
int main(int argc, char **argv) {
    unsigned s, best = 0;
    int ok = slurp(2500, 0) && slurp(2500, 1000);
    int atcap, above;
    for (s = 256; s < 9000; s += 16) if (slurp(s, 0)) best = s; else break;
    atcap = slurp(@CAP@, 0); above = slurp(3500, 0);
    printf("window %d B, chunk %d B: 2500 B script %s; largest slurp (empty heap) ~%u B\n",
           @W@, @C@, ok ? "fits" : "OOMs", best);
    printf("cap %d B %s; 3500 B %s; ceiling in 3200..3500: %s; margin %d B\n", @CAP@,
           atcap ? "fits" : "OOMs", above ? "fits (unexpected)" : "OOMs",
           best >= 3200 && best < 3500 ? "yes" : "no", (int)best - @CAP@);
    ok = ok && atcap && !above && best >= 3200 && best < 3500 && (int)best - @CAP@ >= 256;
    return ok ? 0 : 1;
}
'''.replace('@W@', str(window)).replace('@C@', str(chunk)).replace('@CAP@', str(cap)).replace('@ALLOC@', alloc)
with tempfile.TemporaryDirectory() as t:
    c = os.path.join(t, 'h.c'); exe = os.path.join(t, 'h')
    open(c, 'w').write(prog)
    subprocess.run(['gcc', '-w', '-O1', '-fsanitize=address,undefined', '-o', exe, c], check=True)
    r = subprocess.run([exe], capture_output=True, text=True, env={'ASAN_OPTIONS': 'detect_leaks=0'})
    sys.stdout.write(r.stdout + r.stderr)
    print('check-a21944-slurp-heap: %s' % ('PASS' if r.returncode == 0 else 'FAIL'))
    sys.exit(r.returncode)
