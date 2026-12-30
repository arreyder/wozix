#!/usr/bin/env python3
"""HOST fixture test for tools/a2stack.py (A2-1884)."""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CI = r'''graph: { title: "fx.c"
node: { title: "main" label: "main\nfx.c:1:5\n100 bytes (static)" }
node: { title: "a" label: "a\nfx.c:2:5\n40 bytes (static)" }
node: { title: "b" label: "b\nfx.c:3:5\n300 bytes (static)" }
node: { title: "fx.c:hook" label: "hook\nfx.c:4:5\n500 bytes (static)" }
node: { title: "r" label: "r\nfx.c:5:5\n8 bytes (static)" }
node: { title: "memcpy" label: "memcpy" shape : ellipse }
node: { title: "__indirect_call" label: "Indirect Call Placeholder" shape : ellipse }
edge: { sourcename: "main" targetname: "a" }
edge: { sourcename: "main" targetname: "b" }
edge: { sourcename: "a" targetname: "__indirect_call" }
edge: { sourcename: "b" targetname: "memcpy" }
edge: { sourcename: "main" targetname: "r" }
edge: { sourcename: "r" targetname: "r" }
}
'''


def run(args):
    p = subprocess.run([sys.executable, os.path.join(HERE, 'a2stack.py')] + args,
                       capture_output=True, text=True)
    return p.returncode, p.stdout, p.stderr


def main():
    fails = 0
    with tempfile.TemporaryDirectory() as d:
        open(os.path.join(d, 'fx.ci'), 'w').write(CI)
        cases = [
            (run([d, '--', 'main']), 0, 'main 400 main=100 > b=300',
             'UNMODELED indirect call in a'),
            (run(['--attach', 'a=hook', d, '--', 'main']), 0,
             'main 640 main=100 > a=40 > hook=500', 'recursion via r'),
            (run([d, '--', 'nosuch']), 3, '', 'unknown root'),
            (run([d]), 2, '', ''),
        ]
        for (rc, out, err), erc, eout, eerr in cases:
            ok = rc == erc and eout in out and eerr in err
            fails += not ok
            print('%s rc=%d %s' % ('ok  ' if ok else 'FAIL', rc, out.strip() or err.strip()[:60]))
    print('test-a2stack: %s' % ('PASS' if not fails else 'FAIL'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
