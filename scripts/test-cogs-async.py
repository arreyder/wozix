#!/usr/bin/env python3
"""HOST self-test for the owned async A2CoGS FIFO service and the hardware
capability map (A2-1384 Phase B).

  1. builds and runs sdk/maux/common/test/cogs_async_host_test.c -- the
     submit/poll state machine, interleaved DATA (0x91) / HTTP_DONE (0x95) /
     ERROR (0x93) events, the single-owner EBUSY lockout, the ENODEV
     fallback and the deadline;
  2. builds and runs sdk/maux/common/test/kstat_hw_host_test.c -- the
     SYS_KSTAT op-3 record layout, its MAUX_CAP_* bits and the decoders in
     sdk/maux/common/hwcap.c (the 65C02 fallback path when a coprocessor is
     absent);
  3. checks that the SDK headers the two tests include actually declare what
     they use (a header edit that breaks `<cogs.h>` fails here first);
  4. rebuilds cogs_open_host_test.c under ASan+UBSan (clang's
     -fsanitize-address-use-after-return=always and
     ASAN_OPTIONS=detect_stack_use_after_return=1) so the A2-1499 lifetime
     case fails if aq->x ever points into a popped frame again.

No CoGS hardware and no guest are involved. Run from the repo root:

    python3 scripts/test-cogs-async.py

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
TEST = os.path.join(COMMON, "test")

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


def run_unit(tmp, name, sources, defs=()):
    exe = os.path.join(tmp, name)
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror"] +
                   list(defs) + ["-idirafter", INC] + sources +
                   ["-o", exe], check=True)
    out = subprocess.run([exe], capture_output=True, text=True)
    last = out.stdout.strip().splitlines()[-1] if out.stdout.strip() else ""
    check(out.returncode == 0 and "0 failed" in last,
          "%s passes (%s)" % (name, last))
    return last


def run_unit_sanitized(tmp, name, sources, defs=()):
    """A2-1499: the lifetime case needs ASan's stack-use-after-return
    detection, which only clang's fake stack provides
    (-fsanitize-address-use-after-return=always plus
    detect_stack_use_after_return=1 at run time). Prefer clang; fall back
    to gcc's ASan/UBSan, where the case still runs but a popped frame is
    not visible."""
    cc = shutil.which("clang") or "gcc"
    exe = os.path.join(tmp, name + "-asan")
    flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    if os.path.basename(cc).startswith("clang"):
        flags.append("-fsanitize-address-use-after-return=always")
    subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror"] + flags +
                   list(defs) + ["-idirafter", INC] + sources +
                   ["-o", exe], check=True)
    env = dict(os.environ, ASAN_OPTIONS="detect_stack_use_after_return=1")
    out = subprocess.run([exe], capture_output=True, text=True, env=env)
    last = out.stdout.strip().splitlines()[-1] if out.stdout.strip() else ""
    check(out.returncode == 0 and "0 failed" in last,
          "%s passes under ASan+UBSan (%s)" % (name, last))


def check_header_contract():
    hdr = open(os.path.join(INC, "cogs.h"), errors="replace").read()
    for sym in ("cogs_aq_open", "cogs_aq_submit", "cogs_aq_poll",
                "cogs_aq_write", "cogs_aq_close", "cogs_aq_reset",
                "COGS_AQ_QUARANTINED", "COGS_AQ_CLOCK_BAD", "COGS_AQ_DATA",
                "COGS_AQ_HTTP_DONE", "COGS_AQ_ERROR"):
        check(sym in hdr, "<cogs.h> declares %s" % sym)
    kst = open(os.path.join(INC, "kstat.h"), errors="replace").read()
    for sym in ("struct maux_kstat_hw", "maux_kstat_hw", "maux_hw_has",
                "maux_hw_slot_of", "MAUX_CAP_COGS", "MAUX_HW_SLOTS"):
        check(sym in kst, "<kstat.h> declares %s" % sym)
    # The record is the kernel's ABI: the KESTG write order in ksthw.s and
    # this struct must not drift without both sides changing.
    for needle in ("unsigned char ver;", "unsigned char caps;",
                   "unsigned char banks;", "unsigned char timer_mode;",
                   "unsigned char slots[MAUX_HW_SLOTS];"):
        check(needle in kst, "the op-3 record keeps field %r" % needle)
    port_c = open(os.path.join(COMMON, "cogs_port.c"), errors="replace").read()
    slots = "".join("SLOT_ACCESSORS(%d, %s)\n" % (k, h)
                    for k, h in ((1, "9"), (2, "A"), (3, "B"), (4, "C"),
                                 (5, "D"), (6, "E"), (7, "F")))
    check(slots in port_c and '$C0" #k ' not in port_c,
          "cogs_port.c binds slots 1..7 to $C090..$C0F0 constant addresses")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        run_unit(tmp, "cogs_async_host_test",
                 [os.path.join(COMMON, "cogs_async.c"),
                  os.path.join(TEST, "cogs_async_host_test.c")])
        run_unit(tmp, "kstat_hw_host_test",
                 [os.path.join(COMMON, "hwcap.c"),
                  os.path.join(TEST, "kstat_hw_host_test.c")])
        run_unit(tmp, "cogs_open_host_test",
                 [os.path.join(COMMON, "cogs_async.c"),
                  os.path.join(COMMON, "cogs_open.c"),
                  os.path.join(TEST, "cogs_open_host_test.c")])
        run_unit_sanitized(tmp, "cogs_open_host_test",
                           [os.path.join(COMMON, "cogs_async.c"),
                            os.path.join(COMMON, "cogs_open.c"),
                            os.path.join(TEST, "cogs_open_host_test.c")])
        run_unit(tmp, "cogs_port_host_test",
                 [os.path.join(COMMON, "cogs_port.c"),
                  os.path.join(COMMON, "cogs_lease.c"),
                  os.path.join(TEST, "cogs_port_host_test.c")],
                 defs=("-DCOGS_PORT_HOST_TEST",))
        run_unit_sanitized(tmp, "cogs_port_host_test",
                           [os.path.join(COMMON, "cogs_port.c"),
                            os.path.join(COMMON, "cogs_lease.c"),
                            os.path.join(TEST, "cogs_port_host_test.c")],
                           defs=("-DCOGS_PORT_HOST_TEST",))
        check_header_contract()
    print("test-cogs-async: %d checks, %d failed" % (CHECKS, FAILS))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
