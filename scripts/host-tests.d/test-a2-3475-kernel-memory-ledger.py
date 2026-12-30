#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3475 drop-in: kernel memory ledger fixture + real-artifact gate."""
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TEST = ROOT / 'scripts' / 'test_check_kernel_memory_ledger.py'
cp = subprocess.run([sys.executable, '-I', '-B', str(TEST)],
                    cwd=str(ROOT))
sys.exit(cp.returncode)
