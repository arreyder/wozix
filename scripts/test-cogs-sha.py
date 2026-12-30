#!/usr/bin/env python3
"""HOST oracle for A2-1832 (GitHub #14): sha256sum's CoGS HASH ($30) offer.

  1. builds and runs sdk/maux/common/test/cogs_sha_host_test.c against the
     shipped cogs_sha.c + cogs_async.c + offload.c, plain and under
     ASan+UBSan: 0 B, 1 KiB, 1,037/1,038 B, 2,045 B (card, exact HASH frame
     bytes), 2,046 B and 46 KiB (software by protocol, no card I/O), every
     digest against hashlib, WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0, absent /
     busy / ERROR / short-reply fallbacks, the cogs_aq_submit staging-bound
     fix, and the WOZIX_OFFLOAD_TRACE=1 stderr lines;
  2. applies ports/sbase/patches/*.patch to a pristine sbase export (when
     third_party/src/sbase is present) and checks that the patched
     sha256sum.c uses the full-frame offer and the trace.

No card, no guest, no emulator. Run from the repo root:

    python3 -I -B scripts/test-cogs-sha.py

Exit 0 iff every case passes.
"""
import glob
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(ROOT, "sdk", "maux", "include")
COMMON = os.path.join(ROOT, "sdk", "maux", "common")
SBASE = os.path.join(ROOT, "third_party", "src", "sbase")

CHECKS = 0
FAILS = 0

NEEDLES = (
    "vector 0 B: backend=cogs",
    "vector 1024 B: backend=cogs",
    "vector 2045 B: backend=cogs",
    "vector 2046 B: backend=sw reason=too_large",
    "vector 47104 B: backend=sw reason=too_large",
    "WOZIX_NO_OFFLOAD=1: reason=offload_disabled",
    "WOZIX_OFFLOAD=0: reason=offload_disabled",
    "reason=no_card",
    "reason=busy",
    "ERROR $93: reason=card_error",
    "3-byte overrun",
    "trace: backend=sw reason=too_large line",
    "trace: backend=cogs line",
    "trace: unset prints nothing",
)


def check(cond, what):
    global CHECKS, FAILS
    CHECKS += 1
    print(("ok: " if cond else "FAIL: ") + what)
    if not cond:
        FAILS += 1


def run_unit(tmp, flavor, flags):
    exe = os.path.join(tmp, "cogs_sha_host_test_" + flavor)
    srcs = [os.path.join(COMMON, f) for f in
            ("cogs_sha.c", "cogs_async.c", "offload.c",
             os.path.join("test", "cogs_sha_host_test.c"))]
    b = subprocess.run(["gcc", "-std=c99", "-D_POSIX_C_SOURCE=200809L",
                        "-Wall", "-Wextra", "-Werror"] + flags +
                       ["-I", INC] + srcs + ["-o", exe],
                       capture_output=True, text=True)
    if b.returncode != 0:
        sys.stdout.write(b.stderr)
        check(False, "cogs_sha_host_test builds (%s)" % flavor)
        return
    env = dict(os.environ)
    for k in ("WOZIX_NO_OFFLOAD", "WOZIX_OFFLOAD", "WOZIX_OFFLOAD_TRACE"):
        env.pop(k, None)
    out = subprocess.run([exe], capture_output=True, text=True, env=env)
    lines = out.stdout.strip().splitlines()
    last = lines[-1] if lines else ""
    for ln in lines:
        if ln.startswith("FAIL"):
            print("  " + ln)
    if out.stderr.strip():
        sys.stdout.write(out.stderr)
    check(out.returncode == 0 and "0 failed" in last and not out.stderr.strip(),
          "cogs_sha_host_test passes %s (%s)" % (flavor, last))
    for n in NEEDLES:
        check(n in out.stdout, "cogs_sha_host_test %s covers %s" % (flavor, n))


def check_patch(tmp):
    patches = sorted(glob.glob(os.path.join(ROOT, "ports", "sbase", "patches",
                                            "*.patch")))
    check(any(os.path.basename(p).startswith("0010-") for p in patches),
          "ports/sbase/patches has the 0010 full-frame/trace patch")
    if not os.path.isdir(os.path.join(SBASE, ".git")) and \
            not os.path.exists(os.path.join(SBASE, ".git")):
        print("note: third_party/src/sbase absent; patch-apply check skipped")
        return
    src = os.path.join(tmp, "sbase")
    os.makedirs(src)
    arc = subprocess.run(["git", "-C", SBASE, "archive", "HEAD"],
                         capture_output=True, check=True).stdout
    subprocess.run(["tar", "-x", "-C", src], input=arc, check=True)
    ok = True
    for p in patches:
        with open(p, "rb") as fh:
            r = subprocess.run(["patch", "-s", "-p1", "-d", src], stdin=fh,
                               capture_output=True)
        if r.returncode != 0:
            ok = False
            print("  patch failed: %s" % os.path.basename(p))
    check(ok, "every sbase patch applies to pristine upstream")
    c = open(os.path.join(src, "sha256sum.c"), errors="replace").read()
    for n in ("cogs_sha256_offer", "cogs_sha_trace", "COGS_HASH_HDR",
              "COGS_HASH_MAX + 1", "got > COGS_HASH_MAX"):
        check(n in c, "patched sha256sum.c uses %s" % n)
    check("cogs_aq_hash_once" not in c and "uint8_t buf[BUFSIZ]" not in c,
          "patched sha256sum.c has no staging copy or BUFSIZ stack buffer")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        run_unit(tmp, "plain", ["-O1"])
        run_unit(tmp, "asan-ubsan", ["-O1", "-g", "-fsanitize=address,undefined",
                                     "-fno-sanitize-recover=all",
                                     "-fno-omit-frame-pointer"])
        check_patch(tmp)
    mk = open(os.path.join(ROOT, "Makefile")).read()
    check("resolve_cogs cogs_sha" in mk,
          "Makefile builds cogs_sha into libmaux.a (LLVM-only)")
    print("test-cogs-sha: %d checks, %d failed" % (CHECKS, FAILS))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
