#!/usr/bin/env python3
"""A2-1805 -- the neutral workstation hostname surface, host-side.

Checks the tree itself (no guest boot):
  * etc/hostname is `wozix` -- the file /bin/hostname(1) and httpd read;
  * etc/hosts maps wozix / wozix.wozix.org to 192.0.2.2 and still resolves
    apple2e and apple2e.local (backward compatibility);
  * the workstation image stages etc/hostname in /etc;
  * hostname(1) built from apps/maux/hostname.c prints the file's first
    token, falls back to apple2e, and accepts/rejects set arguments;
  * the shared resolver core answers the real etc/hosts the same way;
  * the audit facts: httpd reads /etc/hostname and httpd_core emits the
    hostname field; logger/logfmt carry no hostname field (RFC 3164
    timestamp + tag only); the maux-patched 0035 patch gives uname -n
    the same file, and a built seeded tree's uname.bin carries the
    high-bit /etc/hostname literal.

Runs plain and under ASan/UBSan (--asan); scripts/test-a21805-hostname.sh
runs both.
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TMP = ROOT / 'build/a21805-hostname'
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


def flags():
    f = ['-std=gnu99', '-O2', '-Wall', '-Wextra',
         '-iquote', 'apps/maux', '-iquote', 'sdk/maux/include']
    if ASAN:
        f += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    return f


env = dict(os.environ)
if ASAN:
    env['ASAN_OPTIONS'] = 'detect_leaks=0'

TMP.mkdir(parents=True, exist_ok=True)

# --- 1. the tracked card configuration ------------------------------------
hn = read('etc/hostname').decode().strip()
check(hn == 'wozix', 'etc/hostname is wozix', repr(hn))


def hosts_names(name):
    out = []
    for raw in read('etc/hosts').decode().splitlines():
        line = raw.split('#', 1)[0]
        toks = line.split()
        if toks and name.lower() in [t.lower() for t in toks[1:]]:
            out.append(toks[0])
    return out


check(hosts_names('wozix') == ['192.0.2.2'], 'etc/hosts: wozix -> 192.0.2.2',
      repr(hosts_names('wozix')))
check(hosts_names('wozix.wozix.org') == ['192.0.2.2'],
      'etc/hosts: wozix.wozix.org -> 192.0.2.2', repr(hosts_names('wozix.wozix.org')))
check('192.0.2.2' in hosts_names('apple2e'),
      'etc/hosts: apple2e still resolves (alias preserved)', repr(hosts_names('apple2e')))
check(hosts_names('apple2e.local') == ['127.0.0.1'],
      'etc/hosts: apple2e.local keeps its 127.0.0.1 mapping',
      repr(hosts_names('apple2e.local')))

hosts_bytes = read('etc/hosts')
rcmax = int(re.search(r'#define RESOLVE_HOSTS_MAX (\d+)',
                      read('sdk/maux/common/resolve.c').decode()).group(1))
check(len(hosts_bytes) <= rcmax,
      'etc/hosts fits the SDK resolver window (%d <= %d)' % (len(hosts_bytes), rcmax),
      '%d bytes' % len(hosts_bytes))

img = read('scripts/build-direct-workstation-image.sh').decode()
check('cp etc/hosts etc/hostname ' in img,
      'workstation image stages etc/hostname in /etc')

# --- 2. hostname(1) end to end against a temp file -------------------------
hnpath = TMP / 'hostname.file'
exe = TMP / 'hostname'
subprocess.check_call(
    ['cc'] + flags() + ['-DHN_PATH="%s"' % hnpath, '-o', str(exe),
                        'apps/maux/hostname.c'], cwd=ROOT)


def run_hn(args=()):
    return subprocess.run([str(exe)] + list(args), capture_output=True,
                          cwd=ROOT, env=env)


hnpath.write_bytes(b'wozix\n')
p = run_hn()
check(p.returncode == 0 and p.stdout == b'wozix\n',
      'hostname(1): prints wozix from /etc/hostname', repr(p.stdout))
hnpath.write_bytes(b'wozix\r\n')
p = run_hn()
check(p.returncode == 0 and p.stdout == b'wozix\n',
      'hostname(1): trims a CRLF line', repr(p.stdout))
hnpath.write_bytes(b'wozix.wozix.org\n')
p = run_hn()
check(p.returncode == 0 and p.stdout == b'wozix.wozix.org\n',
      'hostname(1): prints the stored first token', repr(p.stdout))
hnpath.unlink()
p = run_hn()
check(p.returncode == 0 and p.stdout == b'apple2e\n',
      'hostname(1): apple2e fallback when the file is missing', repr(p.stdout))

p = run_hn(['wozix'])
check(p.returncode == 0 and hnpath.read_bytes() == b'wozix\n',
      'hostname(1): `hostname wozix` writes /etc/hostname', repr(hnpath.read_bytes()))
p = run_hn(['bad name'])
check(p.returncode != 0 and b'invalid' in p.stderr,
      'hostname(1): rejects a name with a space')
p = run_hn(['-x'])
check(p.returncode != 0, 'hostname(1): rejects a leading dash')
p = run_hn(['a' * 63])
check(p.returncode == 0 and hnpath.read_bytes() == b'a' * 63 + b'\n',
      'hostname(1): accepts a 63-byte label')
p = run_hn(['a' * 64])
check(p.returncode != 0, 'hostname(1): rejects a 64-byte label')

# --- 3. the shared resolver core against the real etc/hosts ----------------
core = TMP / 'hosts-core'
src = TMP / 'hosts-core.c'
src.write_text(r'''
#include <stdio.h>
#include <string.h>
#include "host_core.h"
int main(int argc, char **argv)
{
    static char text[HC_HOSTS_MAX];
    char out[HC_OUT_BYTES];
    FILE *f = fopen(argv[1], "rb");
    size_t n;
    int i, got;
    if (!f) return 2;
    n = fread(text, 1, sizeof text, f);
    fclose(f);
    for (i = 2; i < argc; ++i) {
        int j, k;
        memset(out, 0, sizeof out);
        got = hc_hosts_lookup(text, (unsigned)n, argv[i], out, sizeof out);
        printf("%s %d", argv[i], got);
        for (j = 0, k = 0; k < got && j < (int)sizeof out; ++k) {
            printf(" %s", out + j);
            j += (int)strlen(out + j) + 1;
        }
        printf("\n");
    }
    return 0;
}
''')
subprocess.check_call(['cc'] + flags() + ['-o', str(core), str(src)], cwd=ROOT)
p = subprocess.run([str(core), str(ROOT / 'etc/hosts'), 'wozix',
                    'wozix.wozix.org', 'apple2e', 'apple2e.local', 'nope.invalid'],
                   capture_output=True, cwd=ROOT, env=env, text=True)
res = {}
for line in p.stdout.splitlines():
    parts = line.split(' ')
    if len(parts) >= 2:
        res[parts[0]] = (int(parts[1]), parts[2:])
check(p.returncode == 0 and res.get('wozix') == (1, ['192.0.2.2']),
      'resolve core: wozix -> 192.0.2.2', repr(res.get('wozix')))
check(res.get('wozix.wozix.org') == (1, ['192.0.2.2']),
      'resolve core: wozix.wozix.org -> 192.0.2.2', repr(res.get('wozix.wozix.org')))
ae = res.get('apple2e', (0, []))
check(ae[0] == 2 and '127.0.0.1' in ae[1] and '192.0.2.2' in ae[1],
      'resolve core: apple2e lists both loopback and 192.0.2.2', repr(ae))
check(res.get('apple2e.local') == (1, ['127.0.0.1']),
      'resolve core: apple2e.local -> 127.0.0.1', repr(res.get('apple2e.local')))
check(res.get('nope.invalid', (0, []))[0] == 0,
      'resolve core: unknown name has no address')

# --- 4. consumer audit ------------------------------------------------------
httpd = read('apps/maux/httpd.c').decode()
check('/etc/hostname' in httpd and 'host_name' in httpd,
      'httpd reads /etc/hostname for its reported host')
check('s->hostname' in read('apps/maux/httpd_core.h').decode(),
      'httpd_core emits the hostname field (fallback apple2e)')
# A2-1818 supersedes the A2-1805 audit fact here: logger/logfmt now resolve
# the RFC 3164 host from /etc/hostname (first token) with an apple2e fallback
# instead of always emitting "apple2e".
logsrc = (read('apps/maux/logger.c').decode() + read('apps/maux/logfmt.h').decode())
check('lf_set_host' in logsrc and 'hn_read' in logsrc and
      '#define LF_HOST' in logsrc and '"/etc/hostname"' not in logsrc,
      'A2-1818: logger/logfmt resolve the RFC 3164 host via hn_read/lf_set_host, '
      'LF_HOST is only the fallback')
syslogd = (list((ROOT / 'apps/maux').glob('syslogd*')) +
           list((ROOT / 'sdk/maux').rglob('syslogd*')))
check(not syslogd, 'no syslogd binary in the tree (logger is the only syslog client)',
      str([p.name for p in syslogd]))

patches = sorted((ROOT / 'third_party/patches/maux').glob('*A2-1805*'))
check(len(patches) == 1, 'one A2-1805 maux patch file', str([p.name for p in patches]))
if patches:
    ptext = patches[0].read_text()
    check('BUILDNODE' in ptext and 'HNEPATH' in ptext and
          '"/etc/hostname"' in ptext and 'NODEPTR' in ptext,
          '0035: uname.s reads /etc/hostname for the nodename and keeps a fallback')

un = ROOT / 'third_party/src/maux-patched/build/uname.bin'
if un.exists():
    data = un.read_bytes()
    hi = bytes(c | 0x80 for c in b'/etc/hostname')
    fb = bytes(c | 0x80 for c in b'apple2e')
    check(hi in data and fb in data,
          'built uname.bin carries the /etc/hostname path and apple2e fallback')
else:
    print('SKIP built uname.bin (third_party seed absent in this checkout)')

print('test-a21805-hostname[%s]: %d checks, %d failures' %
      (LABEL, checks, len(failures)))
if failures:
    for f in failures:
        print('  FAILED: ' + f)
    sys.exit(1)
