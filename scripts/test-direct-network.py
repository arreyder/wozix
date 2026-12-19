#!/usr/bin/env python3
"""HOST checks for the direct card and launcher. No Docker, MAME or serial I/O."""
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / 'build'


def check_card(image):
    def read(command, path):
        return subprocess.check_output([BUILD / 'tools/a2minix', command, image, path])

    tools = 'netd pppnetd service ifconfig route nslookup a2dump linkmon ping nc httpget nget host telnet netstat inetd'.split()
    for tool in tools:
        path = '/bin/' + tool
        assert b'mode: 0755' in read('stat', path), path
        assert read('cat', path) == (BUILD / 'bin/maux-llvm' / (tool + '.bin')).read_bytes(), path
    for name in ('hosts', 'inetd.conf'):
        assert read('cat', '/etc/' + name) == (ROOT / 'etc' / name).read_bytes()
    assert b'ENABLE_NETD=NO' in read('cat', '/etc/rc.conf').splitlines()
    rc = read('cat', '/etc/rc')
    assert rc.index(b'/var/run/*') < rc.index(b'service boot')
    assert b'type: directory  mode: 0755' in read('stat', '/var/run')
    assert b'netd.conf' not in read('ls', '/var/run')
    print(f'card: PASS ({len(tools)} executables, configs, clean /var/run)')


def check_launcher(work):
    # Isolate all paths. Stub both ends so no real peer or container can run.
    root = work / 'lab'
    for sub in ('scripts', 'emulator/mame', 'build/tools', 'build/disks', 'roms/mame'):
        (root / sub).mkdir(parents=True)
    launcher = root / 'scripts/play-maux.sh'
    shutil.copy(ROOT / 'scripts' / launcher.name, launcher)
    shutil.copy(ROOT / 'emulator/mame/direct-ssc.lua', root / 'emulator/mame')
    card = root / 'build/disks/maux-direct-workstation.hdv'
    card.write_bytes(b'pristine')
    for f in (work / 'play-maux.sh', work / 'docker', root / 'build/tools/a2netgw',
              root / 'build/tools/a2slipd'):
        f.write_text('''#!/usr/bin/env python3
import json, os, signal, sys
from pathlib import Path
name = Path(sys.argv[0]).name
Path(os.environ['LOG'], name).write_text(json.dumps(sys.argv[1:]))
if name.startswith('a2'):
    if os.getenv('FAIL_PEER'):
        sys.exit(9)
    Path(os.environ['LOG'], 'pid').write_text(str(os.getpid()))
    print(name + ' listening on 127.0.0.1:23456, ready', flush=True)
    signal.pause()
''')
        f.chmod(0o755)

    def run(*args, fail=False, **extra):
        log = Path(tempfile.mkdtemp(dir=work))
        env = dict(PATH=str(work) + os.pathsep + os.environ['PATH'], LOG=str(log), **extra)
        r = subprocess.run([launcher, *args], env=env, text=True, capture_output=True, timeout=10)
        assert (r.returncode != 0) == fail, (args, r.stdout, r.stderr)
        if (log / 'pid').exists():
            pid = int((log / 'pid').read_text())
            assert not Path(f'/proc/{pid}').exists(), 'peer leaked'
        calls = {p.name: json.loads(p.read_text()) for p in log.iterdir() if p.name != 'pid'}
        assert not fail or 'docker' not in calls
        return calls

    assert run() == {'play-maux.sh': []}
    assert run('playground', '--slip') == {'play-maux.sh': ['playground', '--slip']}
    for mode in ('', '--netgw', '--slip', '--ppp'):
        calls = run('minix-root', *([mode] if mode else []), SLIP_PCAP='capture file')
        args = calls.pop('docker')
        assert args[args.index('-sl2') + 1] == 'ssc'
        assert args[args.index('-hard') + 1] == '/disk.hdv'
        assert args[args.index('-sl7') + 1] == 'a2sd'
        mounted = Path(next(a.split(':')[0] for a in args if a.endswith(':/disk.hdv')))
        assert mounted != card and mounted.read_bytes() == b'pristine'
        if not mode:
            assert not calls and '-bitb' not in args and '--net=host' not in args
            mounted.write_bytes(b'kept')
            run('--keep', 'minix-root')
            assert mounted.read_bytes() == b'kept'
            continue
        assert '--net=host' in args and 'A2_SSC_FLOW=2:rts' in args and 'A2_SSC_FOLLOW_BAUD=2' in args
        assert args[args.index('-autoboot_script') + 1] == '/direct-ssc.lua'
        assert args[args.index('-sl2:ssc:rs232') + 1] == 'null_modem'
        assert args[args.index('-bitb') + 1] == 'socket.127.0.0.1:23456'
        peer = calls.pop('a2netgw' if mode == '--netgw' else 'a2slipd')
        assert not calls and peer[peer.index('-listen') + 1] == '127.0.0.1:0'
        assert ('-ppp' in peer) == (mode == '--ppp')
        if mode == '--netgw':
            assert '-allow-ping' in peer and '-pcap' not in peer
        else:
            assert peer[peer.index('-pcap') + 1] == 'capture file'
    for pair in [('--netgw', '--slip'), ('--ppp', '--netgw'), ('--slip', '--ppp'), ('--typo',)]:
        assert not run('minix-root', *pair, fail=True)
    calls = run('minix-root', '--netgw', A2_NETGW_CREDITS='8')
    peer = calls['a2netgw']
    assert peer[peer.index('-max-credit') + 1] == '8'
    assert not run('minix-root', '--netgw', fail=True, A2_NETGW_CREDITS='9')
    run('--ppp', 'minix-root', fail=True, FAIL_PEER='1')
    assert card.read_bytes() == b'pristine'
    print('launcher: PASS (default, keep, gateway, SLIP, PPP, conflicts, failed peer, cleanup)')


if __name__ == '__main__':
    check_card(Path(sys.argv[1]) if len(sys.argv) > 1 else BUILD / 'disks/maux-direct-workstation.hdv')
    with tempfile.TemporaryDirectory(prefix='direct net ') as tmp:
        check_launcher(Path(tmp))
