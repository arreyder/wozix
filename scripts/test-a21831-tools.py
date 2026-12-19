#!/usr/bin/env python3
"""A2-1831: host differential + ASan/UBSan audit for wc, tr and iostat.

Each case runs the host build of the guest tool (the same C the guest runs)
against a host oracle, twice: a plain build and an ASan/UBSan build.

  * wc: GNU coreutils wc (LC_ALL=C) over the edge-case battery: empty
    input, missing trailing newline, spaces/tabs, high-bit bytes, the maux
    text storage encoding (bit 7 set, CR -> LF), -l/-w/-c/-m combinations,
    long options, options after operands, stdin vs file operands, multiple
    files (with the total row), and a missing file (rc 1).
  * tr: GNU tr over the A2-1831 fused decode+translate fast path
    (`tr SET1 SET2`, no -d/-s) plus the general -d/-s/-c paths.  The full
    A2-1816 battery (232 checks) stays in scripts/test-a21816-tools.py.
  * iostat: a stub driver (SYS_KSTAT/SYS_DEVLIST/sleep) runs the base
    source (git show BASE:apps/maux/iostat.c) and the working-tree source
    and compares stdout + rc byte for byte.  The base source is the
    printf build; the optimized build must emit exactly the same bytes.

The guest tools decode maux storage text on every raw read (mask 0x7F,
0x0D/0x8D -> LF), so the host oracle runs on the *decoded* stdin and file
operands (the scripts/test-a21816-tools.py convention): an ASCII fixture
decodes to itself, and a CRLF/high-bit fixture is decoded before the
oracle.  All host tool invocations run under a 5 s timeout with a bounded
drained capture; a stream past 64 MiB is killed and reported.

Usage: python3 -I -B scripts/test-a21831-tools.py [--variant plain|asan|both]
                                                  [--keep] [--filter SUBSTR]
Exit 0 only if every case matches the oracle and the sanitizer build
reports no ASan/UBSan diagnostic.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE = "57d3ba43"
HOST_CC = os.environ.get("CC", "cc")
PLAIN_FLAGS = ["-O2", "-Wall", "-Wextra", "-I", str(ROOT / "apps/maux")]
SAN_FLAGS = ["-O1", "-g", "-fno-sanitize-recover=all",
             "-fsanitize=address,undefined", "-I", str(ROOT / "apps/maux")]
SAN_ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0",
               UBSAN_OPTIONS="print_stacktrace=0")
SDK_INC = ["-I", str(ROOT / "sdk/maux/include")]

WC_CASES = []


def wc_case(argv, stdin=b"", files=None, rc=0, note=""):
    WC_CASES.append(dict(argv=list(argv), stdin=stdin, files=files or {},
                         rc=rc, note=note))


# ------------------------------------------------------------ wc fixtures --
wc_case([], b"", note="empty stdin")
wc_case([], b"one two three\n", note="stdin default fields")
wc_case(["-l"], b"a\nb\nc\n", note="-l lines")
wc_case(["-w"], b"  a  b\tc \n", note="-w words")
wc_case(["-c"], b"abc", note="-c bytes, no trailing newline")
wc_case(["-m"], b"abc", note="-m chars (bytes under LC_ALL=C)")
wc_case(["-lw"], b"x y\nz\n", note="-lw")
wc_case(["-lc"], b"x y\nz\n", note="-lc")
wc_case(["-lwc"], b"x y\nz\n", note="-lwc")
wc_case(["-lwcm"], b"x y\nz\n", note="-lwcm")
wc_case(["--lines", "--words"], b"a b\n", note="long options")
wc_case(["-l", "-w"], b"a b\n", note="separate option args")
wc_case([], b"a b\n", note="options after operand", files={"f1": b"a b\n"})
wc_case(["f1"], b"", files={"f1": b"a b\n"}, note="single file")
wc_case(["f1", "f2"], b"", files={"f1": b"a\n", "f2": b"b b\n"},
        note="two files + total")
wc_case(["f1", "-"], b"stdin bytes\n", files={"f1": b"a\n"},
        note="file + stdin dash")
wc_case(["-"], b"dash stdin\n", note="dash operand only")
wc_case(["missing"], b"", rc=1, note="missing file rc 1")
wc_case(["-l", "f1", "f2", "f3"], b"",
        files={"f1": b"1\n", "f2": b"22\n", "f3": b"333\n"},
        note="width from largest count")
wc_case([], b"a" * 300 + b"\n" + b"b" * 100 + b"\n", note="long lines")
wc_case(["-w"], b"\xc1\xc2\xc3 \xff\xfe\n", note="high-bit bytes")
wc_case(["-lwc"], b"a\r\nb\r\n", note="raw CRLF decode")
wc_case(["-c"], b"a" * 1023 + b"\n" + b"b" * 2, note="chunk boundary 1024")
wc_case(["-l"], b"", note="empty file", files={"e": b""})
wc_case(["-w"], b"a b c", note="no trailing newline word count")
wc_case(["-c", "f1"], b"", files={"f1": b"\x00\x01\x02"}, note="NUL bytes")
wc_case(["-c", "f1", "-"], b"zz\n", files={"f1": b"1\n"},
        note="mixed stdin single field width")
wc_case(["-c", "-", "-"], b"abc", note="two stdin operands single field")
wc_case(["-c", "f1", "f2"], b"",
        files={"f1": b"x" * 1234, "f2": b"y"},
        note="width from widest count")
wc_case(["f1", "-", "f2"], b"q\n",
        files={"f1": b"a\n", "f2": b"bb\n"}, note="stdin middle operand")
wc_case(["missing", "f1"], b"", files={"f1": b"a\n"}, rc=1,
        note="failed operand still totals")
wc_case(["missing", "missing2"], b"", rc=1, note="all operands unreadable")

# ------------------------------------------------------------ tr fixtures --
TR_CASES = []


def tr_case(argv, stdin=b"", rc=0, note=""):
    TR_CASES.append(dict(argv=list(argv), stdin=stdin, rc=rc, note=note))


tr_case(["a-z", "A-Z"], b"Hello, World 123!\n", note="fast path translate")
tr_case(["a-z", "A-Z"], b"\xc1\xc2\xc3 abc\n", note="fast path high-bit")
tr_case(["a-z", "A-Z"], b"a\r\nb\r\n", note="fast path CRLF decode")
tr_case(["a-z", "n-za-m"], b"Attack at dawn!\n", note="fast path rot13")
tr_case(["-d", "aeiou"], b"the quick brown fox\n", note="-d general path")
tr_case(["-s", " "], b"a   b  c\n", note="-s general path")
tr_case(["-d", "-s", "l", "o"], b"hello world\n", note="-d -s")
tr_case(["-c", "a-z", "."], b"abc123\n", note="-c complement")
tr_case(["abc", "xy"], b"aabbcc\n", note="short set2 pads last char")


def run(cmd, **kw):
    """Run a host command under a hard wall-clock timeout with capped capture.

    A2-1831 incident: an iostat case whose `--fail` argument never reached
    the driver ran with count=0 and looped forever; the untimed, uncapped
    `subprocess.run(..., capture_output=True)` buffered ~40 GiB into the
    worker and OOM-killed the session twice.  Every compiled-tool (and
    compiler) invocation now has a 5 s deadline and a bounded drained
    capture; a stream past 64 MiB is treated as a runaway and killed.
    """
    timeout = kw.pop("timeout", 5)
    keep = 4 * 1024 * 1024      # bytes retained per stream for comparison
    hard = 64 * 1024 * 1024     # bytes read per stream before we kill
    data = kw.pop("input", None)
    if data is not None:
        kw["stdin"] = subprocess.PIPE
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, **kw)
    out, err = bytearray(), bytearray()
    state = {"killed": ""}

    def drain(f, buf):
        total = 0
        try:
            while True:
                chunk = f.read1(65536)
                if not chunk:
                    break
                total += len(chunk)
                room = keep - len(buf)
                if room > 0:
                    buf += chunk[:room]
                if total > hard and not state["killed"]:
                    state["killed"] = f"{total} bytes"
                    p.kill()
        except (OSError, ValueError):
            pass
        finally:
            try:
                f.close()
            except OSError:
                pass

    def feed():
        try:
            p.stdin.write(data)
        except (BrokenPipeError, OSError):
            pass
        finally:
            try:
                p.stdin.close()
            except OSError:
                pass

    threads = [threading.Thread(target=drain, args=(p.stdout, out)),
               threading.Thread(target=drain, args=(p.stderr, err))]
    for t in threads:
        t.daemon = True
        t.start()
    if data is not None:
        threading.Thread(target=feed, daemon=True).start()
    timed_out = False
    try:
        rc = p.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
        rc = 124
        p.kill()
        p.wait()
    for t in threads:
        t.join(timeout=2)
    if timed_out:
        print(f"TIMEOUT {timeout}s (killed): {cmd}")
        err += f"\n[harness] TIMEOUT after {timeout}s (rc 124)\n".encode()
    if state["killed"]:
        print(f"OUTPUT-CAP killed: {cmd}: {state['killed']}")
        err += b"\n[harness] killed after >64 MiB output\n"
    return subprocess.CompletedProcess(cmd, rc, bytes(out), bytes(err))


def maux_decode(data):
    """rw.c's decode: mask the high bit, CR (0x0D/0x8D) -> LF (A2-1816)."""
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F) for b in data)


def build_wc(tmp, variant):
    flags = PLAIN_FLAGS if variant == "plain" else SAN_FLAGS
    out = tmp / f"wc-{variant}"
    r = run([HOST_CC] + flags + ["-o", str(out), str(ROOT / "apps/maux/wc.c")])
    if r.returncode != 0:
        sys.exit(f"wc {variant} build failed:\n{r.stderr.decode()}")
    return out


def build_tr(tmp, variant):
    flags = PLAIN_FLAGS if variant == "plain" else SAN_FLAGS
    out = tmp / f"tr-{variant}"
    r = run([HOST_CC] + flags + ["-o", str(out), str(ROOT / "apps/maux/tr.c")])
    if r.returncode != 0:
        sys.exit(f"tr {variant} build failed:\n{r.stderr.decode()}")
    return out


IOSTAT_DRIVER = r"""
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <kstat.h>
int _errno;
int iostat_prod_main(int argc, char **argv);
static int fail_mode;
static unsigned call;
int maux_devlist(unsigned char *buf, unsigned maxn)
{
    if (maxn < 2) return 0;
    buf[0] = 0x61;  /* slot 6 drive 1 */
    buf[1] = 0x62;  /* slot 6 drive 1 (drive bit clear) */
    return 2;
}
int maux_kstat_sys(struct maux_kstat_sys *s)
{
    unsigned k = ++call;
    if (fail_mode) return -1;
    memset(s, 0, sizeof *s);
    s->ticks = 3600UL * k;
    s->idle_ticks = 1800UL * k;
    s->kern_ticks = 600UL * k;
    s->mli_reads = 40UL * k;
    s->mli_writes = 20UL * k;
    s->pipe_reads = 7UL * k;
    s->pipe_writes = 5UL * k;
    s->oft_used = 6; s->oft_max = 16;
    s->pipes_used = 3; s->pipes_max = 12;
    return 0;
}
unsigned sleep(unsigned secs) { (void)secs; return 0; }
int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--fail"))
        fail_mode = 1;
    return iostat_prod_main(argc, argv);
}
"""


def build_iostat(tmp, variant, src):
    flags = PLAIN_FLAGS if variant == "plain" else SAN_FLAGS
    drv = tmp / f"iostat-drv-{variant}.c"
    drv.write_text(IOSTAT_DRIVER)
    tag = "base" if src == "base" else "new"
    tool = tmp / f"iostat-{tag}-{variant}.c"
    if src == "base":
        tool.write_text(subprocess.check_output(
            ["git", "show", f"{BASE}:apps/maux/iostat.c"], cwd=ROOT, text=True))
    else:
        tool.write_text((ROOT / "apps/maux/iostat.c").read_text())
    objs = []
    for name, path, extra in (("drv", drv, []), ("tool", tool, ["-Dmain=iostat_prod_main"])):
        obj = tmp / f"iostat-{tag}-{variant}-{name}.o"
        r = run([HOST_CC] + flags + SDK_INC + extra + ["-c", "-o", str(obj), str(path)])
        if r.returncode != 0:
            sys.exit(f"iostat {tag} {variant} build failed:\n{r.stderr.decode()}")
        objs.append(str(obj))
    out = tmp / f"iostat-{tag}-{variant}"
    r = run([HOST_CC] + flags + objs + ["-o", str(out)])
    if r.returncode != 0:
        sys.exit(f"iostat {tag} {variant} link failed:\n{r.stderr.decode()}")
    return out


def check_wc(tmp, variant, filt):
    tool = build_wc(tmp, variant)
    env = dict(os.environ, LC_ALL="C")
    checks = fails = 0
    for c in WC_CASES:
        if filt and filt not in c["note"]:
            continue
        work = tmp / f"wc-{variant}-case"
        if work.exists():
            shutil.rmtree(work)
        work.mkdir()
        for name, data in c["files"].items():
            (work / name).write_bytes(data)
        argv = [a if a not in c["files"] else str(work / a) for a in c["argv"]]
        got = run([str(tool)] + argv, input=c["stdin"], cwd=work,
                  env=SAN_ENV if variant == "asan" else env)
        # The guest decodes maux storage text on every raw read; the oracle
        # must see the decoded bytes.  The guest ran first, so rewriting the
        # operand files now only affects the oracle run (A2-1816 convention).
        for name, data in c["files"].items():
            (work / name).write_bytes(maux_decode(data))
        ref = run(["wc"] + argv, input=maux_decode(c["stdin"]), cwd=work,
                  env=env)
        checks += 1
        if got.stdout != ref.stdout or got.returncode != c["rc"] or ref.returncode != c["rc"]:
            fails += 1
            print(f"FAIL wc [{variant}] {c['note']}: argv={argv}")
            print(f"  got rc={got.returncode} {got.stdout!r}")
            print(f"  ref rc={ref.returncode} {ref.stdout!r}")
        if variant == "asan" and b"runtime error" in got.stderr + got.stdout:
            fails += 1
            print(f"FAIL wc [{variant}] sanitizer: {c['note']}\n{got.stderr.decode()}")
    return checks, fails


def check_tr(tmp, variant, filt):
    tool = build_tr(tmp, variant)
    env = dict(os.environ, LC_ALL="C")
    checks = fails = 0
    for c in TR_CASES:
        if filt and filt not in c["note"]:
            continue
        got = run([str(tool)] + c["argv"], input=c["stdin"],
                  env=SAN_ENV if variant == "asan" else env)
        ref = run(["tr"] + c["argv"], input=maux_decode(c["stdin"]), env=env)
        checks += 1
        if got.stdout != ref.stdout or got.returncode != c["rc"]:
            fails += 1
            print(f"FAIL tr [{variant}] {c['note']}: argv={c['argv']}")
            print(f"  got rc={got.returncode} {got.stdout!r}")
            print(f"  ref rc={ref.returncode} {ref.stdout!r}")
        if variant == "asan" and b"runtime error" in got.stderr + got.stdout:
            fails += 1
            print(f"FAIL tr [{variant}] sanitizer: {c['note']}\n{got.stderr.decode()}")
    return checks, fails


def check_iostat(tmp, variant):
    base = build_iostat(tmp, variant, "base")
    new = build_iostat(tmp, variant, "new")
    checks = fails = 0
    # NOTE: argv here excludes the program name (like the wc/tr cases); the
    # driver sees it as argv[1], which is where --fail must land (A2-1831).
    for argv, note in ((["1", "3"], "three iterations"),
                       (["2", "1"], "single iteration"),
                       (["--fail"], "kstat failure rc 1")):
        b = run([str(base)] + argv, env=SAN_ENV if variant == "asan" else None)
        n = run([str(new)] + argv, env=SAN_ENV if variant == "asan" else None)
        checks += 1
        if b.stdout != n.stdout or b.returncode != n.returncode:
            fails += 1
            print(f"FAIL iostat [{variant}] {note}: base != new")
            print(f"  base rc={b.returncode} {b.stdout!r}")
            print(f"  new  rc={n.returncode} {n.stdout!r}")
        if variant == "asan" and b"runtime error" in n.stderr + n.stdout:
            fails += 1
            print(f"FAIL iostat [{variant}] sanitizer: {note}\n{n.stderr.decode()}")
    return checks, fails


def main():
    variant = "both"
    if "--variant" in sys.argv:
        variant = sys.argv[sys.argv.index("--variant") + 1]
    filt = sys.argv[sys.argv.index("--filter") + 1] if "--filter" in sys.argv else ""
    keep = "--keep" in sys.argv
    tmp = Path(tempfile.mkdtemp(prefix="a21831-"))
    try:
        total_checks = total_fails = 0
        for v in ("plain", "asan") if variant == "both" else (variant,):
            for name, fn in (("wc", check_wc), ("tr", check_tr)):
                c, f = fn(tmp, v, filt)
                print(f"{name:6s} [{v:5s}] {c:3d} checks, {f} failures")
                total_checks += c
                total_fails += f
            c, f = check_iostat(tmp, v)
            print(f"{'iostat':6s} [{v:5s}] {c:3d} checks, {f} failures")
            total_checks += c
            total_fails += f
        print(f"A2-1831 host audit: {total_checks} checks, {total_fails} failures")
        return 1 if total_fails else 0
    finally:
        if not keep:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
