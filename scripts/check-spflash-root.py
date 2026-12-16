#!/usr/bin/env python3
"""A2-1337 HOST sim check: `spflash --status` names the direct-Minix card's
SmartPort slot and mounted root unit from SYS_DEVLIST / maux_vstatfs and
returns rc=0.

usage: check-spflash-root.py SIM SPROM CARD ROOT [--unit2 IMAGE]

The card must carry the A2-1337 `/bin/spflash`. The card's SmartPort card is
in slot 7 (sim default) with unit 1 online:

  * single unit  -> SYS_DEVLIST [0x70]        -> slot 7, root unit 1 (rule 2)
  * --unit2 IMG  -> SYS_DEVLIST [0x70,0xF0]   -> slot 7, root unit 1 (rule 3,
                    the distinct unit-2 Minix superblock does not match the
                    live mount, so the mounted root's signature is unique)

Reuses the booted-card harness in scripts/check-direct-clients.py.
"""
import re
import runpy
import sys
import tempfile
from pathlib import Path


def main():
    if len(sys.argv) not in (5, 7) or (len(sys.argv) == 7 and sys.argv[5] != '--unit2'):
        sys.exit('usage: check-spflash-root.py SIM SPROM CARD ROOT [--unit2 IMAGE]')
    sim, sprom, card, root = map(Path, sys.argv[1:5])
    unit2 = Path(sys.argv[6]) if len(sys.argv) == 7 else None
    suite = runpy.run_path(str(root / 'scripts/check-direct-clients.py'))
    Card, plain = suite['Card'], suite['plain']
    failed = []

    def check(ok, what, detail=''):
        print(f'{"ok" if ok else "FAIL"}: {what} {detail}'.rstrip())
        if not ok:
            failed.append(what)

    with tempfile.TemporaryDirectory() as d:
        c = Card(Path(d), sim, sprom, card, root)
        chip = ['--unit2', str(unit2)] if unit2 else []
        lines = ['spflash --status >/root/sp.out 2>/root/sp.err', 'echo R1=$? >/root/r']
        _, out, read = c.run(lines, chip, noinetd=True)
        rc_txt = plain(read('/root/r') or b'').decode('latin1')
        status = plain(read('/root/sp.out') or b'').decode('latin1').strip()
        err = plain(read('/root/sp.err') or b'').decode('latin1').strip()
    m = re.search(r'R1=(\d+)', rc_txt)
    rc = int(m.group(1)) if m else None
    m = re.search(r'root unit (-?\d+) \(slot (\d+)\)', status)
    ru = int(m.group(1)) if m else None
    slot = int(m.group(2)) if m else None

    mode = 'two units' if unit2 else 'single unit'
    check(rc == 0, f'{mode}: spflash --status rc=0', f'(rc={rc})')
    check(slot == 7, f'{mode}: reports the live slot 7', f'(slot={slot})')
    check(ru == 1, f'{mode}: reports the mounted root unit 1', f'(root={ru})')
    check(err == '', f'{mode}: no fail-closed error on stderr', err)

    if failed:
        sys.exit('check-spflash-root: FAIL ' + '; '.join(failed))
    print('check-spflash-root: PASS')


if __name__ == '__main__':
    main()
