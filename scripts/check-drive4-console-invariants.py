#!/usr/bin/env python3
"""A2-1794: console/PTY layout guard for the physical Drive-4 card.

The A2-1768 card (be527560) wedged a telnet msh and clobbered aux bank 0
$0400-$07FF (the 80-column aux text half) on the physical Enhanced //e
right after `service boot`.  That card is 7d9546d2 plus merge c0e7d17e,
whose 3ff568d2 side carried seven kernel patches that rewrite the
console's IRQ-side input path (TTY_KEYIN / TTY_PUSHKEY / TTY_POLL masking,
the drain claim), move the 128-byte type-ahead ring and its indexes out
of the annex VC_STATE into flat BSS (VC_ST_SIZE 320 -> 256), and change
the shared PRC_READ transfer trim (PTY_CAP/PTY_CAPN).  Neither sim.c nor
MAME reproduces the physical clobber, so the surgical card goes back to
the layout that was clean on the hardware.  This gate pins that:

  1. none of those patches is in os/maux/direct/kernel;
  2. the built listing keeps VC_RAW_BUF inside VC_STATE (VC_STATE <=
     VC_RAW_BUF < VC_ST_END) and VC_ST_SIZE = 320;
  3. b1_pty_open refuses a second open of the SAME direction exactly
     once (A2-1533's rule: the pair-0 console/telnet collision fix,
     without A2-1718's duplicate of it).

usage: check-drive4-console-invariants.py [--root DIR]
Exit 0 PASS, 1 FAIL, 2 missing build.
"""
import argparse
import glob
import os
import re
import sys

SUSPECT = ('A2-1633-pty-cmt-raw-read-debit', 'A2-1633-console-input-races',
           'A2-1662-keyin-atomic', 'A2-1662-console-ring-128',
           'A2-1676-ttk-carry-comment', 'A2-1682-drain-atomic',
           'A2-1682-ring-indexes-global')


def addr_of(listing, label):
    """The address of `label` on its own defining line of the Merlin listing."""
    rx = re.compile(r'\|\s*00/([0-9A-F]{4})[^|]*\|\s*%s\b' % re.escape(label))
    for line in listing:
        m = rx.search(line)
        if m:
            return int(m.group(1), 16)
    return None


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    a = ap.parse_args(argv)
    root = a.root
    fails = []

    series = sorted(os.path.basename(p) for p in glob.glob(
        os.path.join(root, 'os', 'maux', 'direct', 'kernel', '0*.patch')))
    hit = [p for p in series if any(s in p for s in SUSPECT)]
    if hit:
        fails.append('suspect console/PTY patches in the series: %s' % ', '.join(hit))

    lst = os.path.join(root, 'build', 'direct', 'maux', 'build', 'MAUXPLAY.SYSTEM_Output.txt')
    equ = os.path.join(root, 'build', 'direct', 'maux', 'inc', 'tty.equ')
    b1 = os.path.join(root, 'os', 'maux', 'direct', 'bank1_pty.inc')
    for p in (lst, equ):
        if not os.path.isfile(p):
            print('check-drive4-console-invariants: missing %s (build the direct image first)' % p)
            return 2
    listing = open(lst, errors='replace').read().split('\n')
    vs, ve, rb = (addr_of(listing, n) for n in ('VC_STATE', 'VC_ST_END', 'VC_RAW_BUF'))
    if None in (vs, ve, rb):
        fails.append('VC_STATE/VC_ST_END/VC_RAW_BUF not found in the listing (%s %s %s)' % (vs, ve, rb))
    elif not (vs <= rb < ve):
        fails.append('VC_RAW_BUF $%04X is outside VC_STATE $%04X-$%04X (moved to flat BSS)' % (rb, vs, ve))
    m = re.search(r'(?m)^VC_ST_SIZE\s+equ\s+(\d+)', open(equ).read())
    if not m or int(m.group(1)) != 320:
        fails.append('VC_ST_SIZE is %s, want 320' % (m and m.group(1)))

    src = open(b1).read()
    code = '\n'.join(l.split(';', 1)[0] for l in src.split('\n'))
    opens = code[code.index('b1_pty_open:'):]
    opens = opens[:opens.index('@pipes:')] if '@pipes:' in opens else opens
    n_refuse = len(re.findall(r'K_PTY_[MS]REF,x', opens))
    if 'K_ERR_AGAIN' not in opens or n_refuse < 1:
        fails.append('b1_pty_open has no same-direction busy refusal (pair-0 collision)')
    if opens.count("A2-1718") or code.count('@bchk'):
        fails.append('b1_pty_open carries A2-1718\'s duplicate of the A2-1533 refusal')

    for f in fails:
        print('  FAIL ' + f)
    print('check-drive4-console-invariants: %s (%d patches; VC_STATE $%s-$%s, ring $%s)'
          % ('PASS' if not fails else 'FAIL', len(series),
             '%04X' % vs if vs else '?', '%04X' % ve if ve else '?', '%04X' % rb if rb else '?'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
