#!/usr/bin/env python3
"""A2-1814 -- the P2-a2e0-PS1-PROMPT surface, host-side.

Checks the tree itself (no guest boot):
  * etc/profile exists and is exactly one assignment: PS1="a2e0$ "
    (the value keeps its trailing space);
  * scripts/build-direct-workstation-image.sh stages etc/profile in /etc;
  * apps/maux/mshwrap.c reads /etc/profile (MW_PROFILE), parses it with
    profile_core.h and exports each assignment with setenv(..., 0) before
    any mode runs -- so the relay's own prompt and every spawned shell
    (console relay, telnet `-i` passthrough, serial getty pipes, login's
    /bin/msh) see it, while an explicit PS1 override wins;
  * apps/maux/msh.c is untouched: its fallback is still 'msh$ ' and the
    file carries no a2e0 default (0 msh.bin bytes);
  * the prompt matchers that boot the workstation card match a2e0$ (or
    accept both a2e0$ and msh$ where a capture can predate the change);
  * the profile_core.h parser: host test, plain and --asan.

Runs plain and under ASan/UBSan (--asan); scripts/test-a21814-ps1.sh
runs both.
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TMP = ROOT / 'build/a21814-ps1'
ASAN = '--asan' in sys.argv
LABEL = 'asan' if ASAN else 'plain'

checks = 0
failures = []


def check(ok, what, detail=''):
    global checks
    checks += 1
    if not ok:
        failures.append(what + (': ' + detail if detail else ''))
    print(('%s %s' % ('PASS' if ok else 'FAIL', what)) +
          (' [%s]' % detail if detail and not ok else ''))


def read(rel):
    return (ROOT / rel).read_bytes()


TMP.mkdir(parents=True, exist_ok=True)

# ---- 1. the file itself ---------------------------------------------------
prof = read('etc/profile')
check(re.search(rb'^PS1="a2e0\$ "$', prof, re.M) is not None,
      'etc/profile sets PS1="a2e0$ " exactly (trailing space kept)')
check(prof.count(b'PS1=') == 1, 'etc/profile has one PS1 assignment')
check(b'msh$' not in prof, 'etc/profile never mentions the old prompt')
check(prof.isascii() and b'\r' not in prof, 'etc/profile is LF text')

# ---- 2. image staging -----------------------------------------------------
img = read('scripts/build-direct-workstation-image.sh').decode()
check(re.search(r'cp [^\n]*etc/profile[^\n]*"\$W/etc/"', img) is not None,
      'the workstation image stages etc/profile in /etc')

# ---- 3. the wrapper reads and exports it ----------------------------------
wrap = read('apps/maux/mshwrap.c').decode()
check('#define MW_PROFILE    "/etc/profile"' in wrap,
      'mshwrap.c names /etc/profile (MW_PROFILE)')
check('#include "profile_core.h"' in wrap,
      'mshwrap.c includes the profile parser')
check('static void mw_apply_profile(void)' in wrap,
      'mshwrap.c has the profile applier')
check('(void)setenv(k, v, 0);' in wrap,
      'profile values are exported only when not already set (override wins)')
m = re.search(r'\(void\)argc;\n(.*?)\n', wrap)
check(m is not None and 'mw_apply_profile();' in m.group(1),
      'mw_apply_profile runs at the top of main, before any mode dispatch',
      repr(m.group(1)) if m else 'no main head')
check('MW_PROFILE' in wrap and wrap.index('mw_apply_profile();') <
      wrap.index('return mw_passthrough(argc, argv);'),
      'the profile is applied before the first passthrough path')
check('pf_parse_line(line, (int)len, k, sizeof k' in wrap,
      'mshwrap feeds each line through pf_parse_line')

# ---- 4. 0 msh.bin bytes ---------------------------------------------------
msh = read('apps/maux/msh.c').decode()
check("""if (!vget("PS1"))  vset("PS1", "msh$ ", 0);""" in msh,
      'msh.c keeps its own msh$ fallback (unchanged)')
check('a2e0' not in msh and 'profile' not in msh,
      'msh.c has no a2e0 or profile reference (0 msh.bin bytes)')

# ---- 5. the prompt matchers that boot this card ---------------------------
dws = read('scripts/check-direct-workstation.py').decode()
check("PROMPTS = ('a2e0$', 'msh$')" in dws,
      'check-direct-workstation.py accepts a2e0$ and the older msh$')
check('sum(wire.count(p + \' \') for p in PROMPTS) >= 3' in dws,
      'check-direct-workstation.py serial count accepts both prompts')
for rel, needle in [
    ('scripts/check-crtidle-sim.py', "('a2e0$',"),
    ('scripts/check-direct-drv.py', "PROMPT = 'a2e0$'"),
    ('scripts/check-direct-nice-sim.py', "PROMPT = 'a2e0$'"),
    ('scripts/check-direct-slot5.py', "PROMPT = 'a2e0$'"),
    ('scripts/check-direct-cbank.py', "wait = 'a2e0$'"),
    ('scripts/check-w5100-boot.py', "wait = 'a2e0$'"),
    ('scripts/check-cogs-boot.py', "wait = 'a2e0$'"),
    ('scripts/check-direct-clients.py', "'--on', 'a2e0$',"),
    ('scripts/check-direct-httpd.py', "'--on', 'a2e0$',"),
    ('scripts/check-direct-ksock.py', "'--on', 'a2e0$',"),
    ('scripts/check-direct-poll.py', "'--on', 'a2e0$',"),
    ('scripts/check-direct-ppp.py', "'--on', 'a2e0$',"),
    ('scripts/check-direct-ssc-burst.py', "'--on', 'a2e0$', cmd"),
    ('scripts/check-direct-ssc-tx-enable.py', "'--on', 'a2e0$', cmd"),
    ('scripts/check-cli-help-sim.py', "'--on', 'a2e0$',"),
    ('scripts/check-a21122-banks.py', '"--on", "a2e0$",'),
    ('scripts/check-getty-service-sim.py', 'on(("a2e0$",'),
    ('scripts/test-maux-inetd-telnet-sim.py', "b'a2e0$"),
    ('scripts/bench-direct-workstation.py', "'--on', 'a2e0$',"),
    ('scripts/test-msh-lineedit-mame.sh', "'^(a2e0|msh)[$]$'"),
    ('scripts/check-a2913-captures.py', '(?:msh|a2e0)'),
    ('scripts/check-a2917-captures.py', '(?:msh|a2e0)'),
    ('scripts/check-a2920-captures.py', '(?:msh|a2e0)'),
    ('scripts/check-a2923-captures.py', '(?:msh|a2e0)'),
    ('scripts/check-a2937-captures.py', '(?:msh|a2e0)'),
    ('scripts/check-a2939-captures.py', '(?:msh|a2e0)'),
    ('scripts/check-a2942-captures.py', '(?:msh|a2e0)'),
    ('scripts/check-a2945-captures.py', '(?:msh|a2e0)'),
    ('scripts/bench-cogs-offload-ab.py', "PROMPTS = ('msh$', 'a2e0$')"),
]:
    txt = read(rel).decode()
    check(needle in txt, 'matcher updated: %s' % rel, needle)

# ---- 6. parser host test --------------------------------------------------
f = ['-std=gnu99', '-O2', '-Wall', '-Wextra', '-iquote', 'apps/maux']
if ASAN:
    f += ['-O1', '-g', '-fsanitize=address,undefined',
          '-fno-sanitize-recover=all']
exe = TMP / ('profile_core_host_test-' + LABEL)
r = subprocess.run(['cc'] + f + ['-o', str(exe),
                                 'apps/maux/profile_core_host_test.c'],
                   capture_output=True, text=True)
check(r.returncode == 0, 'profile_core_host_test builds', r.stderr[-300:])
env = dict(os.environ)
if ASAN:
    env['ASAN_OPTIONS'] = 'detect_leaks=0'
r = subprocess.run([str(exe), 'etc/profile'], capture_output=True,
                   text=True, cwd=ROOT, env=env)
check(r.returncode == 0, 'profile_core_host_test passes (%s)' % LABEL,
      r.stdout[-200:] + r.stderr[-100:])
m = re.search(r'profile_core_host_test: (\d+) checks, (\d+) failures', r.stdout)
check(m is not None and m.group(2) == '0' and int(m.group(1)) >= 27,
      'profile_core_host_test summary: >=27 checks, 0 failures (%s)' % LABEL,
      r.stdout.strip())

print('test-a21814-ps1 [%s]: %d checks, %d failures' % (LABEL, checks,
                                                       len(failures)))
if failures:
    for f_ in failures:
        print('  FAIL', f_)
    sys.exit(1)
