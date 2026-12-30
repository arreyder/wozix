#!/usr/bin/env python3
"""HOST frame-fixture oracle for cogsfetch and the owned-service callers
(A2-1390 Phase C).

  1. builds and runs apps/maux/cogsfetch_host_test.c against
     sdk/maux/common/cogs_async.c -- a scripted fake card FIFO walks the
     valid HTTPS body, `--json` RETAIN + JSON_GET extraction (multi-chunk
     and JSON_NOPATH), the TLS/cert ERROR $93 path, a redirect with an
     empty body, the CoGS-absent ENODEV fallback, the busy lease, the
     deadline, the HASH $30 one-shot helpers and the timesync clock
     selection;
  2. checks that the guest sources wire what the fixture proves: cogsfetch
     gates on maux_kstat_hw/ENODEV and submits via cogs_aq, timesync's
     --cogs path uses the owned service, and the sha256sum port patch
     carries the HASH fallback.

No card, no guest, no emulator. Run from the repo root:

    python3 scripts/test-cogsfetch.py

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
PATCHES = os.path.join(ROOT, "ports", "sbase", "patches")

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


def run_unit(tmp):
    exe = os.path.join(tmp, "cogsfetch_host_test")
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                    "-I", INC, "-I", APPS,
                    os.path.join(COMMON, "cogs_async.c"),
                    os.path.join(APPS, "cogsfetch_host_test.c"),
                    "-o", exe], check=True)
    out = subprocess.run([exe], capture_output=True, text=True)
    sys.stdout.write(out.stdout)
    lines = out.stdout.strip().splitlines()
    last = lines[-1] if lines else ""
    check(out.returncode == 0 and "0 failed" in last,
          "cogsfetch_host_test passes (%s)" % last)
    for needle in ("valid body", "json:", "cert error", "redirect/empty",
                   "absent", "busy", "timeout", "hash:", "clock:"):
        check(needle in out.stdout, "fixture covered %s" % needle)


def check_wiring():
    fetch = open(os.path.join(APPS, "cogsfetch.c"), errors="replace").read()
    for needle in ("maux_kstat_hw", "MAUX_CAP_COGS", "ENODEV",
                   "cogs_aq_submit", "cogs_aq_poll",
                   "COGSFETCH_HTTP_RETAIN", "COGSFETCH_HTTP_STREAM"):
        check(needle in fetch, "cogsfetch.c wires %s" % needle)
    tsync = open(os.path.join(APPS, "timesync.c"), errors="replace").read()
    for needle in ("cogs_aq_submit", "cogs_aq_poll", "cogs_port_bind",
                   "maux_kstat_hw"):
        check(needle in tsync, "timesync --cogs migrated to %s" % needle)
    core = open(os.path.join(APPS, "cogsfetch_core.h"),
                errors="replace").read()
    for needle in ("cogsfetch_http_build", "cogsfetch_jsonget_build",
                   "cogsfetch_httpdone_parse", "cogsfetch_json_acc_feed"):
        check(needle in core, "cogsfetch_core.h declares %s" % needle)
    hdr = open(os.path.join(INC, "cogs.h"), errors="replace").read()
    for needle in ("cogs_aq_hash_build", "cogs_aq_hash_worthwhile",
                   "cogs_aq_hash_once", "COGS_HASH_MAX", "COGS_HASH_AQ_MAX"):
        check(needle in hdr, "<cogs.h> declares %s" % needle)
    patches = [p for p in os.listdir(PATCHES) if "sha256" in p]
    check(any("cogs" in p for p in patches),
          "a ports/sbase sha256sum CoGS patch exists (%s)" % patches)
    for p in patches:
        if "cogs" in p:
            body = open(os.path.join(PATCHES, p), errors="replace").read()
            for needle in ("cogs_open_default", "cogs_aq_hash_once",
                           "COGS_HASH_AQ_MAX"):
                check(needle in body, "%s wires %s" % (p, needle))


def main():
    with tempfile.TemporaryDirectory() as tmp:
        run_unit(tmp)
        check_wiring()
    print("test-cogsfetch: %d checks, %d failed" % (CHECKS, FAILS))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
