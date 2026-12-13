#!/usr/bin/env python3
"""HOST direct-boot VFS workloads. Run from the lab root.

Usage: python3 scripts/bench-direct-vfs.py SIM CARDROM IMAGE
Uses the built SDK and a2minix. Installs fixtures on a temporary copy.
The cycle and 512-byte I/O window runs from Return consumption to the
completion marker. The simulated SmartPort does not charge device latency.
"""
import importlib.util
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main():
    sim, rom, original = sys.argv[1:]
    sibling = Path(__file__).with_name('bench-direct-workstation.py')
    spec = importlib.util.spec_from_file_location('workstation', sibling)
    workstation = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(workstation)
    workloads = [
        ('httpd-like 3 KiB', 'vfsread'),
        ('httpd-like 4 KiB', 'vfsread /large.html'),
        ('msh PATH', 'true && test 1 = 1 && true && test 1 = 1 && true'),
        ('lsx scan', 'lsx -l /etc && lsx -l /etc && lsx -l /etc'),
    ]
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        image = work / 'card.hdv'
        program = work / 'vfsread'
        index = work / 'index.html'
        large = work / 'large.html'
        shutil.copyfile(original, image)
        subprocess.run(['sdk/maux/bin/mos-maux-clang', '-Oz', '-o', program,
                        'tests/minix-vfs/static-read.c'], check=True)
        body = bytes(offset // 128 + offset % 128 for offset in range(4096))
        index.write_bytes(body[:3072])
        large.write_bytes(body)
        for src, dst, mode, gid in [(program, '/bin/vfsread', '0755', '0x0800'),
                               (index, '/index.html', '0644', '0'),
                               (large, '/large.html', '0644', '0')]:
            subprocess.run(['build/tools/a2minix', 'put', image, src, dst,
                            '--mode', mode, '--gid', gid], check=True)
        print('workload\tcycles\treads\twrites', flush=True)
        for name, command in workloads:
            name, cycles, reads, writes, done = workstation.one(
                sim, rom, image, name, f'{command} || exit', None)
            if not done:
                raise SystemExit(f'{name}: did not complete')
            print(f'{name}\t{cycles}\t{reads}\t{writes}', flush=True)


if __name__ == '__main__':
    main()
