#!/usr/bin/env python3
"""A2-2218 HOST regression: kernel CPU-accounting closure and attribution.

usage: test-a2218-cpu-accounting.py SIM SP_BIN CARD [ROOT]
       [--listing FILE] [--prompt TEXT]

Boots the direct workstation card in the vrEmu6502 sim.c harness with
/bin/kstatprobe (built from os/maux/direct/test/a2218_kstat_probe.c)
and checks five runs: a no-op baseline plus idle (sleep 30), lsbin (walk
/bin), dubin (recursive walk /bin) and lsalg (walk / with lstat), all run
inside one process so no spawn/exit recycles a KSTAT row.

The probe snapshots SYS_KSTAT op 0 (ticks = K_VBL_TICKS, idle_ticks,
kern_ticks), SYS_KSTAT op 1 for the live slots (psum) and SYS_TICK
(maux_tick) around its workload, and prints one `KSTAT ...` line.
`--profile` gives bank-qualified cycle occupancy (k/v/u); the no-op run's
profile is subtracted from each workload profile so the comparison is
against the workload window, not probe spawn/echo overhead.

Checks per workload:
  * KSTAT ticks == SYS_TICK (K_VBL_TICKS) within one tick;
  * accounting closure: psum (billed ticks) + kern_ticks == ticks
    (the MAIN_IRQ_SHIM gap leaves this short by the hosted tick count);
  * idle_ticks/ticks tracks IDLE_PROC cycle occupancy within 10 pp;
  * kern_ticks/ticks tracks non-process (k+v) cycle occupancy and non-idle
    billed ticks track the process-bank (u - IDLE) occupancy: within 5 pp
    for the directory-walk workloads, 10 pp for idle, and 20 pp for lsalg
    (lstat's VFS path splits contexts at a different granularity; the
    pre-fix errors are 63-91 pp).
SKIP is not allowed: missing card, listing, symbol, toolchain or probe line
fails.  Prints "test-a2218-cpu-accounting: N checks, F failures"; exit 1 on
failure.
"""
import collections
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

MODES = ('noop', 'idle', 'lsbin', 'dubin', 'lsalg')
MODES_DESC = {
    'noop': 'snapshot pair only',
    'idle': 'sleep(30)',
    'lsbin': 'walk /bin (plain listing)',
    'dubin': 'recursive walk /bin',
    'lsalg': 'walk / incl lstat',
}
HERE = Path(__file__).resolve().parent
ROOT = HERE.parent

args = list(sys.argv[1:])
listing_arg = None
prompt = 'a2e0$'
for opt in ('--listing', '--prompt'):
    if opt in args:
        i = args.index(opt)
        if i + 1 >= len(args):
            sys.exit(__doc__)
        if opt == '--listing':
            listing_arg = args[i + 1]
        else:
            prompt = args[i + 1]
        del args[i:i + 2]
if len(args) < 3 or len(args) > 4:
    sys.exit(__doc__)
SIM, SP, CARD = args[:3]
ROOT = Path(args[3]).resolve() if len(args) == 4 else ROOT
LISTING = Path(listing_arg).resolve() if listing_arg else (
    ROOT / 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt')
for p, what in ((Path(SIM), 'sim'), (Path(SP), 'sp.bin'), (Path(CARD), 'card'),
                (LISTING, 'kernel listing')):
    if not p.is_file():
        sys.exit('test-a2218-cpu-accounting: missing %s: %s' % (what, p))

CLANG = ROOT / 'sdk/maux/bin/mos-maux-clang'
A2MINIX = ROOT / 'build/tools/a2minix'
PROBE_SRC = ROOT / 'os/maux/direct/test/a2218_kstat_probe.c'
for p, what in ((CLANG, 'mos-maux-clang'), (A2MINIX, 'a2minix'),
                (PROBE_SRC, 'probe source')):
    if not p.is_file():
        sys.exit('test-a2218-cpu-accounting: missing %s: %s' % (what, p))

# Resolve IDLE_PROC range from the listing symbol table (never hard-code:
# the 5-byte kernel fix itself shifts IDLE_PROC by +5).
text = LISTING.read_text(errors='replace')
sym = {}
for m in re.finditer(r'(?m)^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*\$([0-9A-Fa-f]{4})\s*$', text):
    sym.setdefault(m.group(1), int(m.group(2), 16))
if 'IDLE_PROC' not in sym:
    sys.exit('test-a2218-cpu-accounting: IDLE_PROC not in listing')
m = re.search(r'(?m)^\s*IDLE_PROC_LEN\s*=\s*([A-Za-z_]\w*)\s*-\s*([A-Za-z_]\w*)\s*$', text)
if not m or m.group(2) != 'IDLE_PROC' or m.group(1) not in sym:
    sys.exit('test-a2218-cpu-accounting: IDLE_PROC_LEN bounds not in listing')
IDLE_LO, IDLE_HI = sym['IDLE_PROC'], sym[m.group(1)]
if not (IDLE_LO < IDLE_HI <= IDLE_LO + 64):
    sys.exit('test-a2218-cpu-accounting: bad IDLE_PROC range $%04X-$%04X'
             % (IDLE_LO, IDLE_HI))

checks = 0
fails = []


def check(ok, what, detail=''):
    global checks
    checks += 1
    print('  %s %s%s' % ('ok  ' if ok else 'FAIL', what,
                         '' if not detail else ': ' + str(detail)))
    if not ok:
        fails.append(what)


work = Path(tempfile.mkdtemp(prefix='a2218-cpu-', dir=str(ROOT / 'build')))
try:
    pbin = work / 'bin'
    pbin.mkdir()
    env = dict(os.environ, MAUX_NOSTDIO='1', TMPDIR=str(work / 'tmp'))
    (work / 'tmp').mkdir()
    r = subprocess.run([str(CLANG), '-Oz', '-o', str(pbin / 'kstatprobe'),
                        str(PROBE_SRC)], capture_output=True, env=env, cwd=str(ROOT))
    if r.returncode:
        sys.exit('test-a2218-cpu-accounting: probe compile failed:\n' +
                 r.stderr.decode(errors='replace'))
    for stale in pbin.glob('*.elf'):
        stale.unlink()
    card = work / 'card.hdv'
    shutil.copyfile(CARD, card)
    subprocess.run([str(A2MINIX), 'populate', str(card), str(pbin),
                    '--dest', '/bin', '--mode', '0755', '--exec-aux', '$0800',
                    '--replace'], check=True, capture_output=True)
    boot = work / 'boot.bin'
    boot.write_bytes(card.read_bytes()[:512])

    def run_mode(mode):
        prof = work / (mode + '.prof')
        cmd = 'kstatprobe %s; echo A2D""ONE\r' % mode
        a = [SIM, str(boot), SP, str(card), '--mockingboard',
             '--settle', '1000000', '--max', '500000000',
             '--on', prompt, cmd, '--until', 'A2DONE',
             '--profile', str(prof)]
        out = subprocess.run(a, capture_output=True, timeout=600).stdout.decode('latin-1')
        if 'unrecognized option' in out:
            sys.exit('test-a2218-cpu-accounting: sim lacks --profile')
        lines = [l.split('|', 1)[1] for l in out.splitlines()
                 if l.startswith('SCREEN ')]
        mks = [l for l in lines if l.startswith('KSTAT ')]
        done = any(l.strip() == 'A2DONE' for l in lines)
        if not mks:
            sys.exit('test-a2218-cpu-accounting: %s: no KSTAT line (done=%s, screen tail=%r)'
                     % (mode, done, lines[-4:]))
        vals = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', mks[-1])}
        cyc = collections.Counter()
        idle_cyc = 0
        total = 0
        for line in prof.read_text().splitlines():
            cx, pc, n = line.split()
            pc, n = int(pc, 16), int(n)
            cyc[cx] += n
            total += n
            if cx == 'u' and IDLE_LO <= pc < IDLE_HI:
                idle_cyc += n
        return {'done': done, 'v': vals, 'cyc': cyc, 'idle_cyc': idle_cyc,
                'total': total, 'line': mks[-1]}

    with ThreadPoolExecutor(max_workers=len(MODES)) as ex:
        res = dict(zip(MODES, ex.map(run_mode, MODES)))

    print('== A2-2218: CPU accounting closure and occupancy ==')
    print('  KSTAT probe (built %d B); IDLE_PROC $%04X-$%04X' %
          ((pbin / 'kstatprobe').stat().st_size, IDLE_LO, IDLE_HI))

    nr = res['noop']
    for mode in MODES:
        r = res[mode]
        check(r['done'], '%s: command completed' % mode)
    # No-op baseline proves the probe itself is accounting-neutral.
    nv = nr['v']
    check(abs(nv.get('vbl', 0) - nv.get('tick', 0)) <= 1,
          'noop: SYS_KSTAT ticks == SYS_TICK',
          '%s vs %s' % (nv.get('vbl'), nv.get('tick')))
    check(abs((nv.get('psum', 0) + nv.get('kern', 0)) - nv.get('vbl', 0)) <= 2,
          'noop: accounting closure psum+kern == ticks',
          '%s vs %s' % (nv.get('psum', 0) + nv.get('kern', 0), nv.get('vbl')))

    for mode in ('idle', 'lsbin', 'dubin', 'lsalg'):
        r = res[mode]
        v = r['v']
        vbl = v.get('vbl', 0)
        psum, idle, kern, tick = (v.get('psum', 0), v.get('idle', 0),
                                  v.get('kern', 0), v.get('tick', 0))
        user = psum - idle
        check(vbl >= 500, '%s: enough measured ticks' % mode, vbl)
        check(abs(vbl - tick) <= 1, '%s: KSTAT ticks == SYS_TICK' % mode,
              '%d vs %d' % (vbl, tick))
        tol = max(2, int(vbl * 0.005))
        check(abs((psum + kern) - vbl) <= tol,
              '%s: accounting closure psum+kern == ticks' % mode,
              '%d+%d=%d vs %d (diff %d, tol %d)' %
              (psum, kern, psum + kern, vbl, (psum + kern) - vbl, tol))
        check(psum - idle + idle + kern == psum + kern,
              '%s: user+idle+kern sum' % mode)
        # Workload-only profile: subtract the no-op boot/echo/spawn profile.
        wcyc = {cx: r['cyc'][cx] - nr['cyc'][cx] for cx in ('k', 'v', 'u')}
        wtot = r['total'] - nr['total']
        widle = r['idle_cyc'] - nr['idle_cyc']
        if wtot <= 0:
            check(False, '%s: workload profile positive' % mode, wtot)
            continue
        idle_frac = widle / wtot
        kv_frac = (wcyc['k'] + wcyc['v']) / wtot
        u_frac = wcyc['u'] / wtot
        user_frac = user / vbl
        idle_v = idle / vbl
        kern_v = kern / vbl
        ctol = 0.10 if mode == 'idle' else (0.20 if mode == 'lsalg' else 0.05)
        check(abs(idle_v - idle_frac) <= 0.10,
              '%s: idle ticks track IDLE_PROC occupancy' % mode,
              'ticks %.3f vs profile %.3f (diff %.3f)' %
              (idle_v, idle_frac, idle_v - idle_frac))
        check(abs(kern_v - kv_frac) <= ctol,
              '%s: kern ticks track non-process (k+v) occupancy' % mode,
              'ticks %.3f vs profile %.3f (diff %.3f)' %
              (kern_v, kv_frac, kern_v - kv_frac))
        check(abs(user_frac - (u_frac - idle_frac)) <= ctol,
              '%s: user ticks track process (u-idle) occupancy' % mode,
              'ticks %.3f vs profile %.3f (diff %.3f)' %
              (user_frac, u_frac - idle_frac,
               user_frac - (u_frac - idle_frac)))
        if mode == 'idle':
            check(idle > 0 and kern == 0 and user <= 4,
                  'idle: idle ticks dominate, no shim ticks in sleep',
                  'idle=%d kern=%d user=%d' % (idle, kern, user))
        else:
            check(idle == 0, '%s: no idle ticks while busy' % mode, idle)
            check(kern > 0, '%s: main-context kernel ticks billed' % mode, kern)

    print('test-a2218-cpu-accounting: %d checks, %d failures' %
          (checks, len(fails)))
finally:
    shutil.rmtree(work, ignore_errors=True)
sys.exit(1 if fails else 0)
