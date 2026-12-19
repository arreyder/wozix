#!/usr/bin/env python3
"""a2stack -- worst-case stack depth from GCC/Clang call-graph info (A2-1884).

Reads `-fcallgraph-info=su` `.ci` files (VCG format; GCC for RP2350
arm-none-eabi, and any compiler emitting the same format), builds the call
graph, and prints the max-cost path from each root:

    a2stack.py [--attach CALLER=CALLEE ...] [--json] DIR_OR_CI... -- ROOT...

Node cost is the per-function frame size from the `N bytes` label.
Indirect calls (`__indirect_call` targets) are unmodeled: they are reported
as `UNMODELED indirect call in <fn>` on stderr and add 0 bytes unless an
`--attach CALLER=CALLEE` edge models the known target (e.g. a registered hook).
Recursion is cut and flagged.  Functions without a size label (external
libraries, assembler) cost 0 and are listed as `unsized`.

LLVM-MOS: its soft stack is not described by `.ci`; use the same tool only on
.ci output from a compiler that emits it, and treat hardware-stack (JSR) depth
separately.  Exit 0 on success, 2 on usage error, 3 if a root is unknown.
"""
import argparse
import glob
import json
import os
import re
import sys

NODE = re.compile(r'node:\s*\{\s*title:\s*"([^"]+)"\s*label:\s*"([^"]*)"')
EDGE = re.compile(r'edge:\s*\{\s*sourcename:\s*"([^"]+)"\s*targetname:\s*"([^"]+)"')
SIZE = re.compile(r'\\n(\d+) bytes')


def short(title):
    return title.split(':')[-1]


def load(paths):
    nodes, edges = {}, {}
    files = []
    for p in paths:
        if os.path.isdir(p):
            files += glob.glob(os.path.join(p, '**', '*.ci'), recursive=True)
        else:
            files.append(p)
    for f in sorted(files):
        text = open(f, errors='replace').read()
        for m in NODE.finditer(text):
            n = short(m.group(1))
            sz = SIZE.search(m.group(2))
            if sz:
                nodes[n] = max(nodes.get(n) or 0, int(sz.group(1)))
            else:
                nodes.setdefault(n, None)
        for m in EDGE.finditer(text):
            edges.setdefault(short(m.group(1)), set()).add(short(m.group(2)))
    return files, nodes, edges


def analyze(nodes, edges, roots):
    memo, notes = {}, set()
    sys.setrecursionlimit(20000)

    def walk(n, stk):
        if n in stk:
            notes.add('recursion via ' + n)
            return 0, [n + '(recursion)']
        if n in memo:
            return memo[n]
        if '__indirect_call' in n:
            notes.add('UNMODELED indirect call in ' + stk[-1])
            return 0, ['<indirect>']
        best = (0, [])
        for c in sorted(edges.get(n, ())):
            r = walk(c, stk + (n,))
            if r[0] > best[0]:
                best = r
        cost = nodes.get(n) or 0
        if nodes.get(n) is None:
            notes.add('unsized ' + n)
        res = (cost + best[0], ['%s=%d' % (n, cost)] + best[1])
        memo[n] = res
        return res

    return {r: walk(r, ()) for r in roots}, sorted(notes)


def main(argv):
    if '--' not in argv:
        print(__doc__.strip().split('\n\n')[1], file=sys.stderr)
        return 2
    i = argv.index('--')
    ap = argparse.ArgumentParser(prog='a2stack')
    ap.add_argument('--attach', action='append', default=[])
    ap.add_argument('--json', action='store_true')
    ap.add_argument('inputs', nargs='+')
    a = ap.parse_args(argv[:i])
    roots = argv[i + 1:]
    if not roots:
        return 2
    files, nodes, edges = load(a.inputs)
    for spec in a.attach:
        c, _, t = spec.partition('=')
        if c not in nodes or t not in nodes:
            print('a2stack: --attach %s: unknown function' % spec, file=sys.stderr)
            return 3
        edges.setdefault(c, set()).add(t)
    missing = [r for r in roots if r not in nodes]
    if missing:
        print('a2stack: unknown root(s): ' + ' '.join(missing), file=sys.stderr)
        return 3
    res, notes = analyze(nodes, edges, roots)
    for n in notes:
        if not n.startswith('unsized'):
            print('a2stack: ' + n, file=sys.stderr)
    if a.json:
        print(json.dumps({'files': len(files), 'roots': {
            r: {'bytes': s, 'path': p} for r, (s, p) in res.items()},
            'notes': notes}, indent=1))
    else:
        for r, (s, p) in res.items():
            print('%s %d %s' % (r, s, ' > '.join(p)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
