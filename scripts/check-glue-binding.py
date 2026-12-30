#!/usr/bin/env python3
"""A2-845: refuse VRES/VBOOT built against a different kernel.

The glue calls kernel routines by absolute address, taken from the listing
into kbind.inc (build-maux-vfs.sh). `os/maux/build.sh patched` does not
rebuild it, so a kernel change that moves a symbol leaves stale glue that
jumps into the wrong place.

usage: check-glue-binding.py KBIND_INC KERNEL_LISTING
"""
import re
import sys

ALIAS = {'VFS_CLSA': 'CSEG_CLSA', 'COPYOUT': 'COPYOUT_ENTRY'}


def main(kbind, listing):
    text = open(listing, errors='replace').read()
    bound = re.findall(r'^(\w+)\s+=\s+\$([0-9A-F]{4})\s*$',
                       open(kbind).read(), re.M)
    if not bound:
        print('check-glue-binding: FAIL (no symbols in %s)' % kbind)
        return 1
    bad = []
    for sym, value in bound:
        name = sym if sym == 'K_NOSWITCH' else sym[2:]
        for n in (name, ALIAS.get(name), 'K_' + name):
            m = n and re.search(r'^\s+%s\s+=\s+(\S.*?)\s*$' % n, text, re.M)
            if m:
                break
        expr = m and m.group(1).replace('{', '(').replace('}', ')') \
            .replace('$', '0x')
        if not m or not re.fullmatch(r'[0-9a-fA-Fx()+\-* ]+', expr):
            bad.append('%s not in the listing' % sym)
        elif eval(expr) != int(value, 16):
            bad.append('%s glue=$%s kernel=$%04X' % (sym, value, eval(expr)))
    for b in bad:
        print('  stale:', b)
    print('check-glue-binding: ' + ('FAIL (rebuild: GLUE_ONLY=1 bash '
          'scripts/build-maux-vfs.sh)' if bad else
          'PASS (%d symbols)' % len(bound)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(*sys.argv[1:3]))
