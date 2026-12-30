#!/usr/bin/env python3
"""Exercise the installed W5100 driver and utility on the HOST CPU harness."""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:]
W, ROOT = Path(W), Path(ROOT)
A2M = ROOT / 'build/tools/a2minix'
W.mkdir(parents=True, exist_ok=True)

def boot(name, chip=3, cmdline=None, commands=()):
    disk = W / (name + '.hdv')
    bootfile, saved = W / (name + '.boot'), W / (name + '.save')
    shutil.copyfile(IMAGE, disk)
    # A2-1246: this suite reads back the chip's mode/address registers, which
    # a boot-time inetd (a probe plus a listener on >= 8 banks) would move.
    # noinetd keeps the boot's chip use the driver's own.
    path = W / (name + '.txt')
    path.write_text(' '.join(filter(None, (cmdline, 'noinetd'))) + '\n')
    subprocess.run([A2M, 'put', disk, path, '/boot/cmdline'], check=True, capture_output=True)
    bootfile.write_bytes(disk.read_bytes()[:512])
    args = [SIM, bootfile, ROM, disk, '--mockingboard', '--settle', '12000000',
            '--max', '1500000000', '--save', saved]
    if chip:
        args += ['--w5100', str(chip), '03', '1234']
    wait = 'a2e0$'  # A2-1814: /etc/profile PS1
    for i, command in enumerate(commands, 1):
        args += ['--on', wait, command + '; echo E""ND%d\\r' % i]
        wait = 'END%d' % i
    args += ['--until', wait]
    p = subprocess.run(args, capture_output=True, text=True, timeout=300, check=True)
    screen = re.findall(r'(?m)^SCREEN +\d+\|(.*)$', p.stdout)
    io = re.search(r'(?m)^IO w47 (.*) w5100 mr=(\w\w) ar=(\w{4}) reads=(\d+) writes=(\d+)$', p.stdout)
    raw = subprocess.run([A2M, 'cat', saved, '/var/log/dmesg'], capture_output=True, check=True).stdout
    log = ''.join('\n' if (b & 127)==13 else chr(b & 127) for b in raw)
    return screen, log, io

sc, log, io = boot('w5100-present', commands=(
    'w5100ctl',
    'w5100ctl set 203.0.113.3 255.255.255.0 203.0.113.1 02:a2:2e:19:83:02',
    'w5100ctl'))
assert 'Driver w5100: W5100 slot 3' in log, log
assert any('slot 3 ip 10.42.0.2 mask 255.255.255.0' in s for s in sc), sc
assert any('slot 3 ip 203.0.113.3 mask 255.255.255.0' in s for s in sc), sc
assert any('gw 203.0.113.1 mac 02:a2:2e:19:83:02' in s for s in sc), sc
assert io and int(io[4]) > 0 and int(io[5]) > 0, io
# The utility puts the chip's mode and address back as the driver left them (indirect mode
# with auto-increment, the address register just past the profile it wrote).
assert io[2].lower() == '03' and io[3].lower() == '0013', io.groups()

# A bad slot is refused out loud, a slot with no card reads back nothing, and a bad address
# changes nothing: the profile read back afterwards is still the one the driver wrote.
sc, log, io = boot('w5100-args', commands=(
    'w5100ctl --slot 9; echo rc=$?',
    'w5100ctl --slot 5; echo rc=$?',
    'w5100ctl set 10.1.2 255.255.255.0 203.0.113.1 02:a2:2e:19:83:02; echo rc=$?',
    'w5100ctl set 203.0.113.4 255.255.255.0 203.0.113.1 02:a2:2e:19:83; echo rc=$?',
    'w5100ctl --slot 3; echo rc=$?'))
assert any('w5100ctl: slot must be 1..7' in s for s in sc), sc
assert sum('rc=2' in s for s in sc) == 3, sc
assert sum('w5100ctl: invalid address' in s for s in sc) == 2, sc
assert any('w5100ctl: device absent or readback failed' in s for s in sc), sc
assert sum('rc=1' in s for s in sc) == 1 and sum('rc=0' in s for s in sc) == 1, sc
assert any('slot 3 ip 10.42.0.2 mask 255.255.255.0 gw 10.42.0.1' in s for s in sc), sc
assert not any(s.startswith('slot ') and '203.0.113.4' in s for s in sc), sc

sc, log, io = boot('w5100-slot4', chip=4, commands=('w5100ctl',))
assert 'Driver w5100: W5100 slot 4' in log, log
assert any('slot 4 ip 10.42.0.2 mask 255.255.255.0' in s for s in sc), sc
assert io and int(io[4]) > 0, io

# (nodrv=cogs too: cogs.drv reads slot 3's +5, on a W5100 its address high byte, once)
sc, log, io = boot('w5100-off', cmdline='nodrv=nsc nodrv=w5100 nodrv=cogs')
assert 'Driver w5100: off' in log, log
assert io and int(io[4]) == 0 and int(io[5]) == 0, io

sc, log, _ = boot('w5100-absent', chip=False, commands=('w5100ctl; echo rc=$?',))
assert 'Driver w5100: no W5100 found' in log, log
assert any('w5100ctl: device absent or readback failed' in s for s in sc), sc
assert any('rc=1' in s for s in sc), sc
print('check-w5100-boot: PASS (slots 3/4, config readback, opt-out, absence)')
