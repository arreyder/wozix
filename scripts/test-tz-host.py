#!/usr/bin/env python3
"""HOST self-test for the A2-1637 timezone layer.

Builds and runs, plain and under ASan+UBSan:

  1. sdk/maux/common/test/tz_host_test.c -- the POSIX TZ parser, the
     M/J/n transition rules, US/EU/southern DST instants, leap years,
     $TZ vs /etc/timezone precedence and a differential pass against the
     host C library's localtime_r for 14 specs over 2023-2027;
  2. apps/maux/date_host_test.c -- the date_core.h strftime subset over
     the real tz helper (CST/CDT, UTC, truncation, bad conversions);
  3. apps/maux/lsx_host_test.c -- the lsx core, including the new
     timezone-aware -l stamp (lsx_format_date_off);
  4. apps/maux/logger_host_test.c -- logfmt.h, including the optional
     RFC 3164 local timestamp (lf_format_line_at / lf_format_udp_at).

No hardware and no guest are involved.  Run from the repo root:

    python3 scripts/test-tz-host.py

Exit 0 iff every case passes.
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(ROOT, "sdk", "maux", "include")
COMMON = os.path.join(ROOT, "sdk", "maux", "common")
APPS = os.path.join(ROOT, "apps", "maux")

CHECKS = 0
FAILS = 0


def check(cond, what):
    global CHECKS, FAILS
    CHECKS += 1
    if cond:
        print("ok: %s" % what)
    else:
        FAILS += 1
        print("FAIL: %s" % what)


def run_unit(tmp, name, sources, marker, cc=None, flags=None, inc=()):
    exe = os.path.join(tmp, name + ("-san" if flags else ""))
    cmd = [cc or "gcc", "-std=c99", "-Wall", "-Wextra", "-Werror"]
    if flags:
        cmd += flags
    for d in inc:
        cmd += ["-I", d]
    cmd += sources + ["-o", exe]
    subprocess.run(cmd, check=True)
    env = dict(os.environ)
    if flags:
        env["ASAN_OPTIONS"] = "detect_stack_use_after_return=1"
    out = subprocess.run([exe], capture_output=True, text=True, env=env)
    text = out.stdout + out.stderr
    ok = out.returncode == 0 and marker in text
    check(ok, "%s passes%s" % (name, " under ASan+UBSan" if flags else ""))
    if not ok:
        print(text[-600:])


def main():
    tz_c = os.path.join(COMMON, "tz.c")
    tmp = tempfile.mkdtemp(prefix="a2-tz-host-")
    cc = shutil.which("clang") or "gcc"
    san = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    if os.path.basename(cc).startswith("clang"):
        san.append("-fsanitize-address-use-after-return=always")

    # The tz/date tests include "tz.h" from the SDK.  The lsx/logger tests
    # are host-only and must NOT see sdk/maux/include: the LLVM-MOS stdio
    # override would shadow the host libc and crash on Linux.
    units = [
        ("tz_host_test",
         [os.path.join(COMMON, "test", "tz_host_test.c"), tz_c], "0 failed",
         (INC, APPS)),
        ("date_host_test",
         [os.path.join(APPS, "date_host_test.c"), tz_c], "0 failed",
         (INC, APPS)),
        ("lsx_host_test",
         [os.path.join(APPS, "lsx_host_test.c")], "PASS", (APPS,)),
        ("logger_host_test",
         [os.path.join(APPS, "logger_host_test.c")], "0 failed", (APPS,)),
    ]
    for name, sources, marker, inc in units:
        run_unit(tmp, name, sources, marker, inc=inc)
    for name, sources, marker, inc in units:
        run_unit(tmp, name, sources, marker, cc=cc, flags=san, inc=inc)

    shutil.rmtree(tmp, ignore_errors=True)
    print("test-tz-host: %d checks, %d failed" % (CHECKS, FAILS))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
