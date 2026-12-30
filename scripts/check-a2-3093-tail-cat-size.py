#!/usr/bin/env python3
"""A2-3093/A2-3335/A2-3356 MAN-01 + SIZE-01: tail binary/BSS/heap delta + manifest.

Compares the replaced native-asm /bin/tail binary
(third_party/src/maux-patched/build/tail.bin, with its `dum` arena size read
from the assembly source and liba BSS from libabss.s) with the promoted
LLVM-MOS sbase tail ELF (build/bin/ports/tail.bin.elf), runs
check-tool-stack.py, verifies the retained native release /bin/cat is still
byte-identical to third_party/src/maux-patched/build/cat.bin (0 B delta;
A2-3356 SIZE-01 avoids the +9,761 B sbase-cat bloat), and byte-verifies all
thirteen /etc/bin-manifest.txt rows (four promoted sbase + patched
sort/uniq/nl/expand/unexpand/grep/tsort A2-3119/A2-3321/A2-3474/A2-3617
+ native echo/printf A2-3199) against the shipped card bytes.

usage: check-a2-3093-tail-cat-size.py [--json FILE] CARD ROOT
"""
import argparse
import ast
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

TOOLS = ('tail',)
PATCH = {'tail': '0011-tail-cat-maux-conformance.patch',
         'wc': '0013-maux-wc-cut-paste-raw-io.patch',
         'cut': '0013-maux-wc-cut-paste-raw-io.patch',
         'paste': '0013-maux-wc-cut-paste-raw-io.patch'}


def die(msg):
    sys.exit('check-a2-3093-tail-cat-size: ' + msg)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def eval_expr(expr, syms):
    expr = re.sub(r'\$([0-9A-Fa-f]+)',
                  lambda m: str(int(m.group(1), 16)), expr.strip())
    node = ast.parse(expr, mode='eval').body

    def ev(n):
        if isinstance(n, ast.Constant) and isinstance(n.value, int):
            return n.value
        if isinstance(n, ast.Name):
            if n.id not in syms:
                raise KeyError(n.id)
            return syms[n.id]
        if isinstance(n, ast.BinOp) and isinstance(n.op, ast.Add):
            return ev(n.left) + ev(n.right)
        if isinstance(n, ast.BinOp) and isinstance(n.op, ast.Sub):
            return ev(n.left) - ev(n.right)
        if isinstance(n, ast.BinOp) and isinstance(n.op, ast.Mult):
            return ev(n.left) * ev(n.right)
        raise ValueError(ast.dump(n))

    return ev(node)


def parse_asm_bss(path, seed=None):
    """Sum `ds` sizes inside the `dum` block(s) of a Merlin32 source."""
    text = path.read_text(encoding='latin-1')
    syms = dict(seed or {})
    for line in text.splitlines():
        code = line.split(';')[0]
        m = re.match(r'^\s*(\w+)\s+equ\s+(.+?)\s*$', code)
        if m:
            try:
                syms[m.group(1)] = eval_expr(m.group(2).strip(), syms)
            except Exception:
                pass
    in_dum = False
    total = 0
    for line in text.splitlines():
        code = line.split(';')[0].strip()
        if not code:
            continue
        if re.match(r'^dum\s', code):
            in_dum = True
            continue
        if code.startswith('dend'):
            in_dum = False
            continue
        if not in_dum:
            continue
        m = re.match(r'^(\w+)\s+ds\s+(.+)$', code)
        if m:
            total += eval_expr(m.group(2).strip(), syms)
    return total


def run(args, cwd=None):
    return subprocess.run([str(a) for a in args], cwd=cwd,
                          capture_output=True, text=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--json')
    ap.add_argument('card')
    ap.add_argument('root')
    args = ap.parse_args()
    card = Path(args.card)
    root = Path(args.root)
    tc = root / 'toolchains/.install/llvm-mos-repaired/bin'
    a2m = root / 'build/tools/a2minix'
    for p in (card, a2m, tc / 'llvm-size', tc / 'llvm-nm'):
        if not p.exists():
            die('missing %s' % p)
    zp = root / 'third_party/src/maux-patched/inc/zp.equ'
    zp_syms = {}
    for line in zp.read_text(encoding='latin-1').splitlines():
        code = line.split(';')[0]
        m = re.match(r'^\s*(\w+)\s+equ\s+(.+?)\s*$', code)
        if m:
            try:
                zp_syms[m.group(1)] = eval_expr(m.group(2).strip(), zp_syms)
            except Exception:
                pass
    liba_bss = parse_asm_bss(
        root / 'third_party/src/maux-patched/src/liba/libabss.s', zp_syms)
    summary = {'schema': 'a2-3093-size-delta-v1',
               'card': {'path': str(card), 'bytes': card.stat().st_size,
                        'sha256': sha256_file(card)},
               'old_liba_bss': liba_bss, 'tools': {}}
    for tool in TOOLS:
        old_bin = (root / 'third_party/src/maux-patched/build' /
                   (tool + '.bin'))
        new_bin = root / 'build/bin/ports' / (tool + '.bin')
        new_elf = root / 'build/bin/ports' / (tool + '.bin.elf')
        for p in (old_bin, new_bin, new_elf):
            if not p.exists():
                die('missing %s' % p)
        old_arena = parse_asm_bss(
            root / 'third_party/src/maux-patched/src/bin' / (tool + '.s'))
        sz = run([tc / 'llvm-size', new_elf]).stdout.splitlines()
        if len(sz) < 2:
            die('llvm-size failed for %s' % tool)
        nums = sz[1].split()
        text, data, bss_total, dec = (int(nums[0]), int(nums[1]),
                                      int(nums[2]), int(nums[3]))
        sec = {}
        for line in run([tc / 'llvm-size', '-A', new_elf]).stdout.splitlines():
            p = line.split()
            if len(p) == 3 and p[0].startswith('.'):
                sec[p[0]] = int(p[1])
        nm = {}
        for line in run([tc / 'llvm-nm', new_elf]).stdout.splitlines():
            p = line.split()
            if len(p) == 3 and p[2] in (
                    '__heap_start', '__stack', '__heap_default_limit'):
                nm[p[2]] = int(p[0], 16)
        for sym in ('__heap_start', '__stack', '__heap_default_limit'):
            if sym not in nm:
                die('missing %s in %s' % (sym, new_elf))
        stack_room = nm['__stack'] - nm['__heap_start']
        heap_limit = nm['__heap_default_limit']
        st = run([sys.executable, '-I', '-B',
                  root / 'scripts/check-tool-stack.py', new_elf], cwd=root)
        if st.returncode != 0 or 'PASS' not in st.stdout:
            die('check-tool-stack failed for %s: %s%s'
                % (tool, st.stdout, st.stderr))
        tight = next((l.strip() for l in st.stdout.splitlines()
                      if 'tightest:' in l), '')
        # Verify card /bin bytes match new build.
        cr = subprocess.run([str(a2m), 'cat', str(card), '/bin/' + tool],
                            capture_output=True)
        if cr.returncode != 0:
            die('cannot read card /bin/%s' % tool)
        card_bytes = cr.stdout
        if card_bytes != new_bin.read_bytes():
            die('card /bin/%s differs from build/bin/ports' % tool)
        summary['tools'][tool] = {
            'old_bin_bytes': old_bin.stat().st_size,
            'old_bin_sha256': sha256_file(old_bin),
            'old_asm_arena_bss': old_arena,
            'old_static_total_incl_liba_bss':
                old_bin.stat().st_size + liba_bss + old_arena,
            'new_bin_bytes': new_bin.stat().st_size,
            'new_bin_sha256': sha256_file(new_bin),
            'new_elf_text': text,
            'new_elf_data': data,
            'new_elf_bss_section': sec.get('.bss'),
            'new_elf_bss_total': bss_total,
            'new_elf_dec': dec,
            'new_static_total_bin_plus_bss': new_bin.stat().st_size + bss_total,
            'new_heap_start': nm['__heap_start'],
            'new_stack': nm['__stack'],
            'new_free_to_stack': stack_room,
            'new_heap_limit': heap_limit,
            'new_max_retained_window': 0 if tool == 'cat' else 0x4800,
            'new_tightest_frame': tight,
            'bin_delta': new_bin.stat().st_size - old_bin.stat().st_size,
            'bss_delta_asm_arena_to_elf_section':
                (sec.get('.bss', 0) - old_arena),
            'bss_delta_asm_arena_to_elf_total': bss_total - old_arena,
            'static_total_delta': (
                (new_bin.stat().st_size + bss_total) -
                (old_bin.stat().st_size + liba_bss + old_arena)),
        }
        if tool == 'tail' and heap_limit < 0x4800:
            die('tail heap limit %d < 0x4800 global cap' % heap_limit)
    # A2-3356 SIZE-01: native release /bin/cat stays unchanged (+0 B).
    cat_native = root / 'third_party/src/maux-patched/build/cat.bin'
    if not cat_native.exists():
        die('missing %s' % cat_native)
    cr = subprocess.run([str(a2m), 'cat', str(card), '/bin/cat'],
                        capture_output=True)
    if cr.returncode != 0:
        die('cannot read card /bin/cat')
    if cr.stdout != cat_native.read_bytes():
        die('card /bin/cat is not retained native release cat')
    summary['cat_retained_native'] = {
        'bin_bytes': cat_native.stat().st_size,
        'bin_sha256': sha256_file(cat_native),
        'bin_delta': 0,
        'note': 'A2-3356 SIZE-01: native maux 1.0 release cat kept unchanged; '
                'byte-exact raw copy and EISDIR already present',
    }
    # Verify on-card /etc/bin-manifest.txt rows (four promoted sbase tools,
    # main's A2-3119/A2-3321/A2-3474 patched sort/uniq/nl/expand/unexpand/
    # grep rows, A2-3617 tsort and A2-3199 native echo/printf).
    raw = subprocess.run([str(a2m), 'cat', str(card),
                          '/etc/bin-manifest.txt'],
                         capture_output=True)
    if raw.returncode != 0:
        die('cannot read card /etc/bin-manifest.txt')
    lines = raw.stdout.decode('latin-1').splitlines()
    if (len(lines) != 14 or lines[0] !=
            '# name\tsource\tversion\tbuild\tsha256\tbytes\ttoolchain'):
        die('card /etc/bin-manifest.txt is not header + 13 rows')
    rows = {}
    for line in lines[1:]:
        f = line.split('\t')
        if len(f) != 7:
            die('bad manifest row: %r' % line)
        rows[f[0]] = f
    if sorted(rows) != sorted(['wc', 'cut', 'paste', 'tail', 'sort', 'uniq',
                               'nl', 'expand', 'unexpand', 'grep', 'tsort',
                               'echo', 'printf']):
        die('unexpected manifest rows: %r' % sorted(rows))
    for tool, f in rows.items():
        b = subprocess.run([str(a2m), 'cat', str(card), '/bin/' + tool],
                           capture_output=True).stdout
        if tool in PATCH:
            want_src = PATCH[tool]
        elif tool in ('sort', 'uniq'):
            want_src = 'patch 0043'
        elif tool in ('nl', 'expand', 'unexpand'):
            want_src = 'patch 0044'
        elif tool == 'grep':
            want_src = 'patch 0045'
        elif tool == 'tsort':
            want_src = 'patch 0047'
        else:
            want_src = 'third_party/src/maux-patched/src/bin/'
        if f[4] != hashlib.sha256(b).hexdigest() or \
                f[5] != str(len(b)) or want_src not in f[1]:
            die('manifest row mismatch for %s' % tool)
    summary['manifest_rows'] = {
        t: {'bytes': int(f[5]), 'sha256': f[4], 'source': f[1]}
        for t, f in rows.items()}
    text = json.dumps(summary, indent=2, sort_keys=True) + '\n'
    if args.json:
        Path(args.json).write_text(text)
    print(text, end='')
    print('check-a2-3093-tail-cat-size: PASS (%d tool, 13 manifest rows, '
          'native cat retained)' % len(TOOLS))
    return 0


if __name__ == '__main__':
    sys.exit(main())
