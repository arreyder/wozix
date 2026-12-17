#!/usr/bin/env python3
"""HOST frame-fixture oracle for the A2-1397 Phase C callers.

  1. builds and runs sdk/maux/common/test/cogs_callers_host_test.c against
     sdk/maux/common/cogs_async.c -- a scripted fake card FIFO walks the
     RESOLVE ($0B) request/reply, the RANDOM ($31) request/reply, the pkg
     HASH ($30) shape, sha256sum's three known-vector HASH transactions
     (including the >2045-byte fallback and lease cleanup), ERROR/
     whole-frame/malformed replies, the deadline, and the absent-card /
     busy-lease fallbacks;
  2. builds and runs sdk/maux/common/test/random_host_test.c against
     sdk/maux/common/random.c -- the no-CoGS software mixer (success,
     differs between calls, EINVAL);
  3. checks that the guest sources wire what the fixtures prove: httpget's
     https path on the owned service (and its LC engine objects), the
     resolver's CoGS backend installer, the host/fortune/gopherd callers,
     and that pkg's exclusion stays documented.

No card, no guest, no emulator. Run from the repo root:

    python3 scripts/test-cogs-callers.py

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
TESTDIR = os.path.join(COMMON, "test")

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


def build_run(tmp, name, sources, needles, extra=()):
    exe = os.path.join(tmp, name)
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                    "-I", INC, "-I", APPS] + list(extra) + sources +
                   ["-o", exe], check=True)
    out = subprocess.run([exe], capture_output=True, text=True)
    sys.stdout.write(out.stdout)
    lines = out.stdout.strip().splitlines()
    last = lines[-1] if lines else ""
    check(out.returncode == 0 and "0 failed" in last,
          "%s passes (%s)" % (name, last))
    for needle in needles:
        check(needle in out.stdout, "%s covered %s" % (name, needle))


def read(path):
    return open(path, errors="replace").read()


def check_wiring():
    httpget = read(os.path.join(APPS, "httpget.c"))
    for needle in ("cogs_open_default", "cogs_aq_submit", "cogs_aq_poll",
                   "COGSFETCH_OP_HTTP", "COGSFETCH_HTTP_STREAM",
                   "COGSFETCH_HTTP_HDRS", "COGS_AQ_HTTP_DONE",
                   "no A2CoGS card", "DHTTPGET_USE_LC"):
        check(needle in httpget, "httpget.c wires %s" % needle)
    mk = read(os.path.join(ROOT, "Makefile"))
    for needle in ("COGS_LC_OBJS", "-DHTTPGET_USE_LC",
                   "cogs_port cogs_open resolve_cogs", "random"):
        check(needle in mk, "Makefile wires %s" % needle)
    rc = read(os.path.join(COMMON, "resolve_cogs.c"))
    for needle in ("maux_resolve_set_chip_backend", "maux_kstat_hw",
                   "ENOSYS", "cogs_open_default", "cogs_aq_resolve_once"):
        check(needle in rc, "resolve_cogs.c wires %s" % needle)
    async_src = read(os.path.join(COMMON, "cogs_async.c"))
    for needle in ("cogs_aq_resolve_build", "COGS_RESOLVE_OP",
                   "cogs_aq_resolve_once"):
        check(needle in async_src, "cogs_async.c wires %s" % needle)
    check("maux_resolve_install_cogs" in read(os.path.join(APPS, "host.c")),
          "host.c installs the CoGS RESOLVE backend")
    rand = read(os.path.join(COMMON, "random.c"))
    for needle in ("cogs_aq_random_once", "cogs_open_default",
                   "maux_random_seed", "maux_random_bytes"):
        check(needle in rand, "random.c wires %s" % needle)
    for tool in ("fortune.c", "gopherd.c"):
        check("maux_random_seed" in read(os.path.join(APPS, tool)),
              "%s seeds from maux_random_seed" % tool)
    check("cogs_aq_random_once" in rand,
          "random.c uses the one-shot RANDOM helper")
    check("cogs_aq_random_once" in read(os.path.join(INC, "cogs.h")),
          "<cogs.h> declares cogs_aq_random_once")
    rand_tool = read(os.path.join(APPS, "rand.c"))
    for needle in ("maux_random_bytes", "maux_random_seed", "RANDOM ($31)"):
        check(needle in rand_tool, "rand.c wires %s" % needle)
    play = read(os.path.join(ROOT, "scripts", "build-playground-card.sh"))
    check("rand" in play.split('TOOLS="', 1)[1].split('"', 1)[0].split(),
          "rand ships in the playground tool list")
    ts = read(os.path.join(APPS, "timesync.c"))
    check("cogs_aq_time_once" in ts and "cogs_open_default" in ts,
          "timesync.c runs one owned clock transaction per command")
    check("cogs_aq_submit" not in ts and "cogs_aq_poll" not in ts and
          "cogs_port_bind" not in ts,
          "timesync.c has no raw FIFO transaction loop left")
    check("cogs_aq_time_once" in read(os.path.join(COMMON, "cogs_async.c")),
          "cogs_async.c implements cogs_aq_time_once")
    check("cogs_aq_time_once" in read(os.path.join(INC, "cogs.h")),
          "<cogs.h> declares cogs_aq_time_once")
    hdr = read(os.path.join(INC, "cogs.h"))
    for needle in ("cogs_aq_resolve_parse", "cogs_aq_random_parse",
                   "COGS_RESOLVE_REPLY", "COGS_RANDOM_REPLY"):
        check(needle in hdr, "<cogs.h> declares %s" % needle)
    check("maux_resolve_install_cogs" in read(os.path.join(INC, "resolve.h")),
          "<resolve.h> declares the installer")
    check("maux_random_bytes" in read(os.path.join(INC, "maux.h")),
          "<maux.h> declares maux_random_bytes")
    pkg = read(os.path.join(APPS, "pkg.c"))
    check("PKG_COGS_OFFLOAD" in pkg and "12,032" in pkg,
          "pkg.c documents the measured HASH-offload size blocker")
    check("pkg_cogs_fits" in pkg and "COGS_HASH_AQ_MAX" in pkg,
          "pkg.c pins the HASH offer cap for the offload")
    patch = read(os.path.join(ROOT, "ports", "sbase", "patches",
                             "0008-sha256sum-cogs-hash-fallback.patch"))
    check("cogs_open_default" in patch and "cogs_aq_hash_once" in patch,
          "sha256sum's HASH offer uses the shared opener and one-shot helper")
    check("cogs_aq_hash_once" in read(os.path.join(INC, "cogs.h")),
          "<cogs.h> declares cogs_aq_hash_once")
    check("cogs_aq_resolve_once" in read(os.path.join(INC, "cogs.h")),
          "<cogs.h> declares cogs_aq_resolve_once")
    resolve = read(os.path.join(COMMON, "resolve.c"))
    check(resolve.index("if (chip_backend)") < resolve.index("chip_dns(name"),
          "resolve.c tries the CoGS backend before the W5100 UDP DNS path")
    check("cogs_aq_resolve_once" in read(os.path.join(COMMON, "resolve_cogs.c")),
          "resolve_cogs.c drives the shared resolve-once helper")
    # A2-1426: timesync --cogs on the shared time-once helper; the 1904
    # epoch (2082844800) stays distinct from the RFC 868 1900 epoch.
    ts = read(os.path.join(APPS, "timesync.c"))
    for needle in ("cogs_aq_time_once", "cogs_tick_wait", "2208988800UL",
                   "2082844800"):
        check(needle in ts, "timesync.c wires %s" % needle)
    check("cogs_round_trip" not in ts and "cogs_time.h" not in ts,
          "timesync.c drops its private round-trip and cogs_time.h")
    check("cogs_aq_time_once" in read(os.path.join(INC, "cogs.h")),
          "<cogs.h> declares cogs_aq_time_once")
    check("COGS_EPOCH_1904" in read(os.path.join(INC, "cogs.h")) and
          "2082844800UL" in read(os.path.join(INC, "cogs.h")),
          "<cogs.h> pins COGS_EPOCH_1904 at 2082844800")
    check("cogs_aq_time_once" in async_src,
          "cogs_async.c implements cogs_aq_time_once")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        # Append-style needles (A2-1424 feedback): one per line so a parallel
        # branch adding a caller never conflicts on a fixed tuple.
        needles = []
        needles.append("resolve:")
        needles.append("resolve-once:")
        needles.append("random:")
        needles.append("time:")
        needles.append("time-once:")
        needles.append("hash:")
        needles.append("sha256:")
        needles.append("txn:")
        needles.append("absent")
        needles.append("busy")
        build_run(tmp, "cogs_callers_host_test",
                  [os.path.join(COMMON, "cogs_async.c"),
                   os.path.join(TESTDIR, "cogs_callers_host_test.c")],
                  needles)
        needles = []
        needles.append("sw: fill")
        needles.append("sw: consecutive")
        build_run(tmp, "random_host_test",
                  [os.path.join(COMMON, "random.c"),
                   os.path.join(TESTDIR, "random_host_test.c")],
                  needles)
        # End-to-end resolve.c fall-through (A2-1424): the shipped resolver
        # under a fake ksock/CoGS/gateway, so literal -> hosts -> CoGS -> UDP
        # -> gateway is exercised as one pipeline.  Paths point at the
        # per-run temp dir the fixture creates.
        rdir = os.path.join(tmp, "resolv")
        os.makedirs(rdir)
        needles = []
        needles.append("resolve:")
        needles.append("falls through")
        needles.append("gateway:")
        build_run(tmp, "resolve_fallback_host_test",
                  [os.path.join(COMMON, "resolve.c"),
                   os.path.join(TESTDIR, "resolve_fallback_host_test.c")],
                  needles,
                  extra=("-D_POSIX_C_SOURCE=200809L",
                         '-DMAUX_RESOLVE_HOSTS_PATH="%s/hosts"' % rdir,
                         '-DMAUX_RESOLVE_CONF_PATH="%s/resolv.conf"' % rdir,
                         "-Wl,--wrap=read", "-Wl,--wrap=write",
                         "-Wl,--wrap=close"))
        check_wiring()
    print("test-cogs-callers: %d checks, %d failed" % (CHECKS, FAILS))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
