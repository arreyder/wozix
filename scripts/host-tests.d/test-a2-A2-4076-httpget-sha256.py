#!/usr/bin/env python3
# a2-host-only: no
"""A2-4076 (gh#43): httpget --sha256 permanent regression.

1. Host: apps/maux/test/httpget_sha_host_test.c under ASan+UBSan with
   -fstrict-aliasing -Wstrict-aliasing=1 -Werror (FIPS vectors at every
   chunking, strict 64-hex parser, HTTP_DONE total_len exact/mismatch/absent
   check (A2-4160 F6), shared httpget_fmt.h hg_snprintf patterns including
   conversions/width/truncation (A2-4172 USER-01/02), and -o temp/rename
   fail-closed contract).
2. 65C02 guest (cmdsim / vrEmu6502), the actual built httpget.bin: CLI
   acceptance/rejection (-h, valid --sha256, '@', backtick, 63 chars,
   missing argument, -I --sha256) -- all rejected during argv parsing,
   before any network or file state.
3. 65C02 guest: the same httpget_sha.h core compiled with httpget's -Oz
   LLVM-MOS flags into a small driver (apps/maux/test/httpget_sha_guest.c)
   hashes empty / "abc" / 4096 B multi-chunk streams in 512 B reads; the
   digest is compared with hashlib and the cycles per 64-byte block are
   measured (4096 B run minus empty run, / 64) and held under a ceiling.

Needs mos65c02 (LLVM-MOS) + cmdsim, hence a2-host-only: no.
Usage: test-a2-A2-4076-httpget-sha256.py [--root DIR] [--keep]
"""
import argparse, hashlib, os, re, shutil, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CYCLES_PER_BLOCK_MAX = 260000   # measured ~ see A2-4076 report; PR #174 asm was 1,199,000


def untext(b):
    return bytes(0x0A if c == 0x8D else c & 0x7F for c in b)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=str(ROOT))
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    root = Path(a.root).resolve()
    jobs = os.environ.get("A2_MAKE_JOBS", "4")
    tmp = Path(tempfile.mkdtemp(prefix="a2-4076-"))
    fails = []

    def check(name, cond, info=""):
        print(("PASS " if cond else "FAIL ") + name + ("" if cond else f": {info}"))
        if not cond:
            fails.append(name)

    try:
        # 1. host ASan/UBSan
        hb = tmp / "hosttest"
        subprocess.run(["cc", "-std=c99", "-D_DEFAULT_SOURCE", "-O1", "-g", "-Wall", "-Wextra",
                        "-Werror", "-fstrict-aliasing", "-Wstrict-aliasing=1",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-o", str(hb),
                        str(root / "apps/maux/test/httpget_sha_host_test.c")], check=True)
        r = subprocess.run([str(hb)], capture_output=True, timeout=60)
        check("host asan+ubsan httpget_sha_host_test", r.returncode == 0, r.stderr[-400:])
        check("host HTTP_DONE total_len exact/mismatch/absent (F6)",
              b"httpdone total_len check: PASS" in r.stdout, r.stdout[-300:])
        check("host hg_snprintf format patterns (A2-4172 USER-01/02)",
              b"hg_snprintf format check: PASS" in r.stdout, r.stdout[-300:])

        # guest builds
        vr = root / "tools/vendor/vrEmu6502/src"
        sim = tmp / "cmdsim"
        subprocess.run(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC", "-I", str(vr), "-o", str(sim),
                        str(root / "os/maux/direct/test/cmdsim.c"), str(vr / "vrEmu6502.c")], check=True)
        # Pass the repo-relative target (EVID-01). Makefile expands
        # $(BIN) through ROOT := $(abspath .), so a tiny supplemental makefile
        # aliases that relative target to the exact $(BIN) target; resolves
        # --root once, clean trees build, and stale sources cannot slip past
        # an existing binary because the real target keeps its dependencies.
        hg_target = "build/bin/maux-llvm/httpget.bin"
        hg = root / hg_target
        alias_mk = tmp / "httpget-target.mk"
        alias_mk.write_text("build/bin/maux-llvm/httpget.bin: $(BIN)/maux-llvm/httpget.bin\n")
        subprocess.run(["make", "-C", str(root), "-f", "Makefile",
                        "-f", str(alias_mk), f"-j{jobs}", hg_target],
                       check=True, stdout=subprocess.DEVNULL)
        drv = tmp / "shaguest.bin"
        subprocess.run([str(root / "sdk/maux/bin/mos-maux-clang"), "-Oz", "-o", str(drv),
                        str(root / "apps/maux/test/httpget_sha_guest.c")], check=True, cwd=root)

        n = [0]

        def run(binp, argv, stdin=b""):
            n[0] += 1
            d = tmp / f"c{n[0]}"; d.mkdir()
            (d / "in").write_bytes(stdin)
            cmd = [str(sim), str(binp), str(d / "in"), str(d / "out"), str(d / "err"), "400000000"]
            for x in argv:
                cmd += ["--arg", x]
            p = subprocess.run(cmd, capture_output=True, timeout=300)
            if p.returncode in (124, 125):
                raise AssertionError(f"cmdsim rc {p.returncode}: {p.stderr[:300]!r}")
            m = re.search(rb"cycles=(\d+)", p.stderr)
            out = untext((d / "out").read_bytes()) if (d / "out").exists() else b""
            err = untext((d / "err").read_bytes()) if (d / "err").exists() else b""
            return p.returncode, out, err, int(m.group(1)) if m else -1

        # 2. CLI on the real httpget.bin
        good = hashlib.sha256(b"abc").hexdigest()
        rc, out, err, _ = run(hg, ["httpget", "-h"])
        check("httpget -h rc0 + usage names --sha256", rc == 0 and b"--sha256" in err, (rc, err))
        bad_args = {
            "missing": ["--sha256"],
            "at": ["--sha256", "@" + good[1:], "http://203.0.113.1/x"],
            "backtick": ["--sha256", "`" + good[1:], "http://203.0.113.1/x"],
            "63char": ["--sha256", good[:63], "http://203.0.113.1/x"],
            "65char": ["--sha256", good + "0", "http://203.0.113.1/x"],
        }
        for k, v in bad_args.items():
            rc, out, err, _ = run(hg, ["httpget"] + v)
            check(f"httpget --sha256 reject {k}", rc == 2 and b"64 hex digits" in err, (rc, err))
        rc, out, err, _ = run(hg, ["httpget", "-I", "--sha256", good, "http://203.0.113.1/x"])
        check("httpget -I --sha256 rejected (usage, rc2)", rc == 2 and b"usage:" in err, (rc, err))
        rc, out, err, _ = run(hg, ["httpget", "--sha256", good])
        check("httpget valid --sha256 without URL -> usage rc2 (digest accepted)",
              rc == 2 and b"usage:" in err and b"64 hex" not in err, (rc, err))

        # 3. guest SHA core: digests + cycles/block
        # printable 7-bit, no CR/LF: cmdsim stdin applies the maux text decode
        big = bytes(0x21 + (i * 7 + 3) % 94 for i in range(4096))
        cyc = {}
        for name, data in (("empty", b""), ("abc", b"abc"), ("4096", big)):
            want = hashlib.sha256(data).hexdigest()
            rc, out, err, cy = run(drv, ["sha", want], data)
            check(f"guest sha256 {name}", rc == 0 and out == (want + "\nmatch\n").encode(), (rc, out))
            cyc[name] = cy
        rc, out, err, _ = run(drv, ["sha", hashlib.sha256(b"abd").hexdigest()], b"abc")
        check("guest sha256 mismatch detected", rc == 1 and out.endswith(b"mismatch\n"), (rc, out))
        per = (cyc["4096"] - cyc["empty"]) // 64
        print(f"cycles: empty={cyc['empty']} abc={cyc['abc']} 4096={cyc['4096']} per_block={per}")
        check(f"guest cycles/block {per} <= {CYCLES_PER_BLOCK_MAX}", 0 < per <= CYCLES_PER_BLOCK_MAX)
    except Exception as e:  # build or harness failure is a test failure
        print(f"FAIL harness: {e}")
        fails.append("harness")
    finally:
        if a.keep:
            print(f"kept {tmp}")
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    print(f"A2-4076 httpget --sha256: {'FAIL' if fails else 'PASS'} ({len(fails)} failures)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
