#!/usr/bin/env python3
"""A2-1469 HOST oracle for `top -c`, the coprocessor/expansion panel.

  1. builds and runs apps/maux/top_core_host_test.c against
     sdk/maux/common/cogs_async.c and hwcap.c -- the golden parse/format rows
     (9/11/17-byte STATUS replies, caps/slots/mem/timer/net rows) and the
     probe over a scripted fake FIFO (present, foreign event, card ERROR,
     deadline, busy lease, closed session);
  2. builds the real apps/maux/top.c against apps/maux/top_host_stub.c (mock
     SYS_KSTAT op 0/3, SYS_NET, maux_tick, and a scripted cogs_open_default)
     and runs `top -c -n 1` for the present / absent / busy / timeout /
     ENOSYS-op-3 scenarios, checking the exact panel lines and exit 0;
  3. runs `top -n 1` without -c and proves the old batch output is unchanged;
  4. when the guest top.bin.elf exists, proves hw_cogs_row really is in the
     Language Card overlay ($D000+), which is what keeps the flat image's
     soft-stack room (check-tool-stack.py owns the byte budget).

No card, no guest, no emulator. Run from the repo root:

    python3 scripts/test-top-coproc.py

Exit 0 iff every case passes.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(ROOT, "sdk", "maux", "include")
APPS = os.path.join(ROOT, "apps", "maux")
COMMON = os.path.join(ROOT, "sdk", "maux", "common")
TOOLCHAIN = os.path.join(ROOT, "toolchains", ".install", "llvm-mos-repaired", "bin")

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


def run(cmd, env=None, cwd=None):
    e = dict(os.environ)
    if env:
        e.update(env)
    return subprocess.run(cmd, capture_output=True, text=True, env=e, cwd=cwd)


def run_suite(tmp, name, sources, extra=()):
    exe = os.path.join(tmp, name)
    cmd = ["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror"] + list(extra)
    # A2-1637: APPS first, the maux headers as -idirafter -- prio.c includes
    # <sys/resource.h>, and the maux copy (id_t, no host typedefs) must not
    # shadow the host's.
    cmd += ["-I", APPS, "-idirafter", INC] + sources + ["-o", exe]
    subprocess.run(cmd, check=True)
    out = subprocess.run([exe], capture_output=True, text=True)
    sys.stdout.write(out.stdout)
    lines = out.stdout.strip().splitlines()
    last = lines[-1] if lines else ""
    check(out.returncode == 0 and "0 failed" in last,
          "%s passes (%s)" % (name, last))


def build_fixture(tmp):
    exe = os.path.join(tmp, "top_host_fixture")
    cmd = ["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror",
           "-Wno-unused-function", "-Wno-format-truncation", "-O2",
           "-D_POSIX_C_SOURCE=200809L", "-I", APPS, "-idirafter", INC,
           os.path.join(APPS, "top.c"),
           os.path.join(APPS, "top_host_stub.c"),
           os.path.join(COMMON, "cogs_async.c"),
           os.path.join(COMMON, "hwcap.c"), "-o", exe]
    subprocess.run(cmd, check=True)
    return exe


def panel_lines(exe, scenario, args=("-c", "-n", "1")):
    out = run([exe] + list(args), env={"TOP_HOST_SCENARIO": scenario})
    return out.returncode, out.stdout.splitlines(), out.stderr.splitlines()


def main():
    tmp = tempfile.mkdtemp(prefix="a21469-")

    print("== top_core_host_test (parse/format/probe over a fake FIFO) ==")
    run_suite(tmp, "top_core_host_test",
              [os.path.join(APPS, "top_core_host_test.c"),
               os.path.join(COMMON, "cogs_async.c"),
               os.path.join(COMMON, "hwcap.c")], extra=("-O2",))

    print("== top -c fixture (mock SYS_KSTAT + cogs_open_default) ==")
    exe = build_fixture(tmp)

    rc, lines, _ = panel_lines(exe, "present")
    check(rc == 0, "present: top -c -n 1 exits 0")
    for want in (
        "HW   : v1 caps serial,mb,ramworks,cogs,w5100,nsc | drivers 3",
        "Slots: 4:A2CoGS 5:W5100 7:NSClock",
        "Mem  : RamWorks 48 banks | proc 28/40 (10 free, 2 cache) | pool 5/8 free",
        "Timer: MB VIA (Mockingboard) (60 Hz)",
        "Net  : ssc yes | w5100 yes @5 | link inactive",
        "CoGS : link up ip 10.42.0.23 rssi -52 dBm heap 212K sock 1",
        "CoGS : temp 41.2C 5V 5012mV up 123s",
    ):
        check(want in lines, "present: %s" % want)

    rc, lines2, _ = panel_lines(exe, "present")
    check(rc == 0 and lines2 == lines, "present: the panel is deterministic")

    rc, lines, _ = panel_lines(exe, "absent")
    check(rc == 0, "absent: top -c -n 1 exits 0")
    check("CoGS : absent (no A2CoGS card)" in lines,
          "absent: one clean absent line")
    check("HW   : v1 caps serial,mb,ramworks | drivers 0" in lines,
          "absent: the capability map still reports what is there")
    check("Net  : ssc yes | w5100 no | link inactive" in lines,
          "absent: no W5100 is claimed")
    check(not any(l.startswith("CoGS : temp") for l in lines),
          "absent: no detail row is invented")

    rc, lines, _ = panel_lines(exe, "busy")
    check(rc == 0 and "CoGS : busy (FIFO leased by another process)" in lines,
          "busy: a held lease is a clean busy line, exit 0")

    rc, lines, _ = panel_lines(exe, "timeout")
    check(rc == 0 and "CoGS : unavailable (no STATUS reply in 300 ms)" in lines,
          "timeout: the deadline is a clean unavailable line, exit 0")

    rc, lines, _ = panel_lines(exe, "noop3")
    check(rc == 0, "noop3: top -c -n 1 exits 0 on a pre-op-3 kernel")
    check("HW   : SYS_KSTAT op 3 unavailable (no hw map)" in lines,
          "noop3: the missing hw map is one line")
    check("Slots: (none published)" in lines, "noop3: no slot map is claimed")
    check("CoGS : absent (no A2CoGS card)" in lines,
          "noop3: the ENODEV fallback still lands cleanly")

    rc, lines, _ = panel_lines(exe, "present", args=("-n", "1"))
    check(rc == 0, "batch: top -n 1 without -c exits 0")
    check(not any(l.startswith(("HW   :", "Slots:", "CoGS :", "Timer:", "Net  :"))
                  for l in lines),
          "batch: top -n 1 keeps the old output (no panel)")
    check(any(l.startswith("PID PPID ST BNK") for l in lines),
          "batch: the process table header is still there")

    rc, lines, err = panel_lines(exe, "present", args=("-Z",))
    check(rc == 1 and any("-c" in l and "usage" in l for l in err),
          "usage: an unknown option exits 1 and documents -c")

    elf = os.path.join(ROOT, "build", "bin", "maux-llvm", "top.bin.elf")
    if os.path.exists(elf):
        nm = os.path.join(TOOLCHAIN, "llvm-nm")
        out = run([nm, elf])
        addr = None
        for line in out.stdout.splitlines():
            p = line.split()
            if len(p) == 3 and p[2] == "hw_cogs_row":
                addr = int(p[0], 16)
        check(addr is not None and addr >= 0xD000,
              "guest: hw_cogs_row is in the Language Card overlay (addr %s)"
              % (hex(addr) if addr is not None else "missing"))
    else:
        print("note: build/bin/maux-llvm/top.bin.elf absent; LC placement not checked")

    print("%d checks, %d failed" % (CHECKS, FAILS))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
