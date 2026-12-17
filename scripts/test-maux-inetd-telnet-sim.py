#!/usr/bin/env python3
"""A2-1533: the inetd telnet session in sim.c against the W5100 model.

usage: test-maux-inetd-telnet-sim.py SIM SPROM CARD ROOT

Boots the workstation card (inetd auto-starts on the chip) and drives port
23 with the simulator's scripted clients, then checks the response and the
CONSOLE screen:

  * `uname -a\\r\\n` + `exit` relays the command and its output cleanly (no
    `usage:` -- the argument was not corrupted) and the session closes;
  * `cd home\\r\\nls\\r\\npwd\\r\\nexit` is rapid typeahead in one segment:
    every line runs, in order, nothing is dropped;
  * the console screen shows NONE of the session text.  Before A2-1533 the
    kernel let a second open of the same PTY direction succeed, so
    pty_open_any handed inetd the console shell's pair: the telnet bytes and
    the console interleaved (the physical corrupted-command / delayed-flush
    report) and the session's output painted the local screen.  The screen
    check is the collision's signature; the response checks are the
    corruption's.

HOST only (vrEmu6502); no MAME.
"""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SIM, SPROM, CARD, ROOT = map(Path, sys.argv[1:5])
FAILED = []
CONSOLE_BAN = (b'uname', b'cd home', b'pwd', b'date', b'exit')


CHECKS = [0]


def check(good, name, detail=''):
    CHECKS[0] += 1
    if not good:
        FAILED.append(name)
        print(f'telnet-sim FAIL {name} {detail}')


def run(tmp, request, name):
    """One boot with one scripted client on port 23; returns (response, out)."""
    card = tmp / f'{name}.hdv'
    shutil.copyfile(CARD, card)
    req = tmp / f'{name}.req'
    req.write_bytes(request)
    res = tmp / f'{name}.res'
    args = [SIM, tmp / 'boot', SPROM, card, '--mockingboard',
            '--max', '200000000', '--w5100', '3', '--w5100-net',
            '--w5100-http', '23', req, res]
    (tmp / 'boot').write_bytes(card.read_bytes()[:512])
    out = subprocess.run(args, capture_output=True, check=True,
                         timeout=900).stdout.decode('latin1')
    return (res.read_bytes() if res.exists() else b''), out


def main():
    tmp = Path(tempfile.mkdtemp(prefix='a2-1533-telnet-'))
    # case 1: one command and output, clean, then exit
    r1, o1 = run(tmp, b'uname -a\r\nexit\r\n', 'uname')
    check(b'msh$ uname -a\r\n' in r1 and b'Wozix ' in r1,
          'uname -a relayed with its output', repr(r1[:120]))
    check(b'usage:' not in r1, 'no corrupted-argument usage error', repr(r1[:160]))
    check(b'msh$ exit\r\n' in r1, 'exit reached the shell', repr(r1[-40:]))
    check(re.search(r'(?m)^W5HTTP 0 .*close=([1-9]\d*)', o1) is not None,
          'the session closed (inetd tore it down)',
          next((m[0] for m in re.finditer(r'(?m)^W5HTTP 0 .*$', o1)), ''))
    # case 2: rapid typeahead in one segment, every line in order
    r2, o2 = run(tmp, b'cd home\r\nls\r\npwd\r\nexit\r\n', 'typeahead')
    want = [b'msh$ cd home\r\n', b'msh$ ls\r\n', b'apple\r\n',
            b'msh$ pwd\r\n', b'/home/\r\n', b'msh$ exit\r\n']
    pos = 0
    for w in want:
        i = r2.find(w, pos)
        check(i >= 0, f'typeahead line {w!r} present and in order', repr(r2))
        if i >= 0:
            pos = i + len(w)
    check(re.search(r'(?m)^W5HTTP 0 .*close=([1-9]\d*)', o2) is not None,
          'the typeahead session closed',
          next((m[0] for m in re.finditer(r'(?m)^W5HTTP 0 .*$', o2)), ''))
    # case 3: the console is untouched by the session (the pair collision's
    # signature: pre-fix the commands and outputs painted the local screen)
    for o, name in ((o1, 'uname'), (o2, 'typeahead')):
        lines = [m[1] for m in re.finditer(r'(?m)^SCREEN +\d+\|(.*)$', o)]
        for ban in CONSOLE_BAN:
            hit = [l for l in lines if ban.decode() in l]
            check(not hit, f'console clean of {ban.decode()!r} ({name})',
                  '; '.join(hit))
    print('telnet-sim: %d checks, %d failed' % (CHECKS[0], len(FAILED)))
    shutil.rmtree(tmp, ignore_errors=True)
    return 1 if FAILED else 0


if __name__ == '__main__':
    sys.exit(main())
