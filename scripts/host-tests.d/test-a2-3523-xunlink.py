#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3523 HOST regression: SDK typed delete (SYS_XUNLINK).

Compiles the real sdk/maux/common/fs.c + osmaperrno.c for the host
against scripts/test-a2-3523/harness.c (a fake kernel VFS behind
maux_syscall/maux_mkpath/stat) and runs it: unlink/rmdir must use
SYS_XUNLINK modes, refuse the wrong type with EISDIR/ENOTDIR
leaving the operand alive, map non-empty dirs to ENOTEMPTY, and
fall back to stat+DESTROY answers on a stock kernel (NOSYS).
The kernel-half atomicity (GFI+DESTROY in one syscall body) is
covered by the maux-patched build gates, not this host test.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SDK = os.path.join(ROOT, "sdk", "maux")
TD = os.path.join(ROOT, "scripts", "test-a2-3523")


def main():
    with tempfile.TemporaryDirectory(prefix="a2-3523-") as td:
        exe = os.path.join(td, "xunlink_probe")
        # -idirafter the host libc: the SDK's sys/types.h does
        # #include_next, so -nostdinc alone cannot compile. The shim and
        # SDK -I dirs still win over the system headers.
        multiarch = subprocess.run(["gcc", "-print-multiarch"], check=True,
                                   capture_output=True, text=True).stdout.strip()
        own = subprocess.run(["gcc", "-print-file-name=include"], check=True,
                             capture_output=True, text=True).stdout.strip()
        cmd = [
            "gcc", "-nostdinc",
            "-I", os.path.join(TD, "shim"),
            "-I", os.path.join(SDK, "include"),
            "-I", os.path.join(SDK, "common"),
            "-isystem", own,
            "-idirafter", os.path.join("/usr/include", multiarch),
            "-idirafter", "/usr/include",
            os.path.join(TD, "harness.c"),
            os.path.join(SDK, "common", "fs.c"),
            os.path.join(SDK, "common", "osmaperrno.c"),
            "-o", exe,
        ]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            print("A2-3523 compile FAIL\n" + r.stderr[-3000:])
            return 1
        r = subprocess.run([exe], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        if r.returncode != 0 or "RESULT PASS" not in r.stdout:
            print("A2-3523: FAIL")
            return 1
    print("A2-3523: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
