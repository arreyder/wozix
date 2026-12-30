#!/usr/bin/env python3
# a2-host-only: yes (host C compiler with ASan+UBSan; no guest, no MAME)
"""A2-4082 (GH #75): fiber-aware I/O readiness waits, HOST.

Compiles the shipped sdk/maux/common/pthread.c + pthread_wait.c under
PTHREAD_HOST_SIM with tests/host/pthread_wait_host_test.c (fake SYS_POLL
kernel) using ASan+UBSan into a private temp dir, then also reruns the
existing #27 tests/host/pthread_host_test.c. Needs no build/ artifacts.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("cc") or "gcc"
FLAGS = ["-std=gnu99", "-Wall", "-Wextra", "-Werror", "-g",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
         "-DPTHREAD_HOST_SIM", "-I", str(ROOT / "sdk/maux/include")]
CASES = [
    ("pthread_wait", ["tests/host/pthread_wait_host_test.c",
                      "sdk/maux/common/pthread.c",
                      "sdk/maux/common/pthread_wait.c"], "ALL PASS"),
    ("pthread_27", ["tests/host/pthread_host_test.c",
                    "sdk/maux/common/pthread.c"], "PTHREADTEST PASS"),
]


def main():
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:detect_stack_use_after_return=0")
    rc = 0
    with tempfile.TemporaryDirectory(prefix="a2-4082-") as td:
        for name, srcs, marker in CASES:
            exe = Path(td) / name
            c = subprocess.run([CC, *FLAGS, "-o", str(exe), *[str(ROOT / s) for s in srcs]],
                               capture_output=True, text=True)
            if c.returncode:
                print(f"FAIL {name}: compile\n{c.stderr[-2000:]}")
                rc = 1
                continue
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, env=env)
            out = r.stdout[-4000:]
            ok = r.returncode == 0 and marker in out and "FAIL:" not in out
            print(out)
            print(f"{'PASS' if ok else 'FAIL'} {name}")
            rc |= 0 if ok else 1
    return rc


if __name__ == "__main__":
    sys.exit(main())
