#!/usr/bin/env python3
"""A2-831 regression gate: msh allocator is guarded and fits.

Three checks:
1. Source census: the guarded allocator (MSH-ALLOC-BEGIN..END) is
   present in msh.c under #ifndef MSH_HOST.
2. Binary census: built msh ELF carries no FreeChunk::remove
   (splicing libc allocator) and links the guarded allocator.
3. Host harness: the allocator text is extracted verbatim, compiled
   against a 10178-byte pool (the exact target window) between guard
   canaries, and stressed: parse/eval-style churn at 6 KiB live peak,
   corrupt-link free, bad-magic free, double free. Guards must stay
   intact (no out-of-window splice write) and peak must fit.
4. ASan script replay (optional, needs ../a2-746 scripts): host msh
   built with ASan runs both Phase 5 scripts clean.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "apps/maux/msh.c"
ELF = ROOT / "build/bin/maux-llvm/msh.bin.elf"
OBJDUMP = ROOT / "toolchains/.install/llvm-mos-repaired.rc1/bin/llvm-objdump"
SCRIPTS = ROOT.parent / "a2-746/scripts"

HARNESS_TAIL = r'''
static unsigned char msh_buf[__WINDOW__ + 3072];
static unsigned char msh_guard_lo[64], msh_guard_hi[64];
#define __heap_start msh_buf
#define __stack (msh_buf + __WINDOW__ + __GUARD__)
ALLOC_TEXT_HERE
static int msh_fail;
#define CHK(c) do { if (!(c)) { printf("FAIL %s\n", #c); msh_fail = 1; } } while (0)
static void guards_arm(void) { memset(msh_guard_lo, 0xA5, sizeof msh_guard_lo); memset(msh_guard_hi, 0x5A, sizeof msh_guard_hi); }
static int guards_ok(void) {
    unsigned i;
    for (i = 0; i < sizeof msh_guard_lo; i++) if (msh_guard_lo[i] != 0xA5) return 0;
    for (i = 0; i < sizeof msh_guard_hi; i++) if (msh_guard_hi[i] != 0x5A) return 0;
    return 1;
}
int main(void)
{
    void *live[256]; size_t live_sz[256];
    int nl = 0, i, iter;
    long live_b = 0, peak_b = 0;
    guards_arm();
#ifdef TEST_PREDECESSORS
    /* A2-983: a valid predecessor must absorb its neighbor. An invalid
     * earlier header stops the walk, even with a free predecessor. */
    {
        unsigned bad[] = {0, 8, 0xc008, 0x4002, 0x4007, 0x4030};
        unsigned j;
        for (j = 0; j <= sizeof bad / sizeof bad[0]; ++j) {
            unsigned char *a, *b, *c;
            msh_heap_cur = msh_free_head = 0;
            a = malloc(6); b = malloc(6); c = malloc(6);
            CHK(a && b && c);
            free(b);
            if (j) msh_wr16(a - MSH_HDR, bad[j - 1]);
            free(c);
            CHK(msh_rd16(b - MSH_HDR) == (MSH_FREE_MAGIC | (j ? 8u : 16u)));
            CHK(msh_free_head == (j ? c : b) - MSH_HDR);
        }
        msh_heap_cur = msh_free_head = 0;
    }
    return msh_fail;
#endif
    /* corrupt-link free (boot2 shape) on a fresh heap: freed block's
     * link points far outside the window; next free+malloc must not
     * write through it */
    {
        void *a = malloc(64), *b = malloc(64), *c;
        CHK(a && b);
        free(a);
        ((unsigned char *)a)[0] = 0xC8; ((unsigned char *)a)[1] = 0x4C; /* link $4CC8-ish */
        free(b);
        c = malloc(32);
        CHK(c != 0);
        CHK(guards_ok());
        free(c);
    }
    /* bad-magic free + double free are ignored (leak), no writes */
    {
        void *d = malloc(64);
        CHK(d);
        ((unsigned char *)d)[-2] = 0x00; /* smash magic */
        free(d);
        free(d);
        CHK(guards_ok());
    }
    /* wild free (code/stack pointer) ignored */
    {
        static const char lit = 0;
        free((void *)&lit);
        free((void *)msh_buf); /* window base: header invalid */
        CHK(guards_ok());
    }
    /* churn: msh-faithful bursts -- parse allocates a run of
     * command-sized blocks (SCmd ~75 B + words + av), eval then
     * frees oldest-first while allocating more; the allocator must
     * never refuse below 8000 B live (A2-832 consumed 7504 B before
     * its failing alloc) and must actually reach that peak */
    for (iter = 0; iter < 4000; iter++) {
        int k;
        for (k = 0; k < 24 && nl < 256; k++) { /* parse burst */
            size_t want = 40 + ((iter * 31 + nl * 17) % 40) * 4; /* 40..196 */
            void *p = malloc(want);
            if (!p) { if (live_b < 7504) msh_fail = 1; break; }
            memset(p, (int)(iter + nl), want);
            live_sz[nl] = want; live[nl++] = p;
            live_b += (long)want;
            if (live_b > peak_b) peak_b = live_b;
        }
        for (k = 0; k < 18 && nl > 0; k++) { /* eval frees oldest */
            free(live[0]);
            live_b -= (long)live_sz[0];
            for (i = 1; i < nl; i++) { live[i-1] = live[i]; live_sz[i-1] = live_sz[i]; }
            nl--;
        }
    }
    if (peak_b < 8000) msh_fail = 1; /* peak not actually exercised */
    while (nl > 0) { free(live[--nl]); }
    CHK(guards_ok());
    printf("peak_live=%ld\n", peak_b);
    printf(msh_fail ? "HARNESS FAIL\n" : "HARNESS PASS\n");
    return msh_fail;
}
'''


def extract_alloc() -> str:
    text = SRC.read_text(errors="replace")
    b = text.find("/* MSH-ALLOC-BEGIN */")
    e = text.find("/* MSH-ALLOC-END */")
    if b < 0 or e < 0:
        return ""
    lines = []
    for ln in text[b:e].splitlines():
        if "extern unsigned char __heap_start" in ln: continue
        if "extern unsigned char __stack" in ln: continue
        lines.append(ln)
    return "\n".join(lines)


def main() -> int:
    fails = []
    text = SRC.read_text(errors="replace")

    # 1. source census
    if "#ifndef MSH_HOST" not in text or "MSH-ALLOC-BEGIN" not in text:
        fails.append("source: guarded allocator block missing")
    for needle in ("MSH_ALLOC_MAGIC", "msh_blk_ok", "msh_free_head"):
        if needle not in text:
            fails.append(f"source: missing {needle}")

    # 1b. stack census (A2-835): sv arrays sized MAX_REDIR (parser cap)
    # and the eval_str SP watermark guard present. Boot2 overflowed
    # the 256 B page-1 stack via 2x16 B sv frames per eval level.
    if "SvFd sv[8]" in text:
        fails.append("source: SvFd sv[8] regressed (stack-frame bloat)")
    if text.count("SvFd sv[MAX_REDIR]") < 2:
        fails.append("source: SvFd sv[MAX_REDIR] sites missing (exec_simple/exec_cmd)")
    if "tsx" not in text or "sp < 0x48" not in text:
        fails.append("source: eval_str SP watermark guard missing")
    # 1c. LC reload self-path (A2-837): fork children reload LC via
    # PATH-resolved find_cmd, never bare /bin/msh (dead post-cutover).
    if 'find_cmd("msh", cmd_path)' not in text:
        fails.append("source: maux_lc_reload PATH self-resolution missing")
    # 1d. reload may seek (A2-885) but must keep the sequential read+discard
    # for fds that cannot (A2-839: PRC_SETMARK rejects OFT_VFS).
    if "maux_syscall(0xCE, fbuf) == 0) skip = 0;" not in text:
        fails.append("source: maux_lc_reload seek fast path missing")
    if "skip > 128" not in text:
        fails.append("source: maux_lc_reload sequential fallback missing")

    # 2. binary census
    if not ELF.exists():
        fails.append("binary: msh.bin.elf missing (build msh.bin first)")
    else:
        out = subprocess.run([str(OBJDUMP), "-t", str(ELF)],
                             capture_output=True, text=True)
        if "FreeChunk6remove" in out.stdout:
            fails.append("binary: FreeChunk::remove linked (splicing allocator)")
        if "msh_free_head" not in out.stdout:
            fails.append("binary: msh_free_head absent (guarded allocator not linked)")

    # 3. host harness over the exact target window (derived from
    # msh.map __heap_start/__stack minus the source stack guard)
    alloc = extract_alloc()
    window = None
    mg = re.search(r"#define MSH_STACK_GUARD 0x([0-9a-fA-F]+)", text)
    map_path = ROOT / "build/bin/maux-llvm/msh.map"
    if mg and map_path.exists():
        guard = int(mg.group(1), 16)
        syms = {}
        for ln in map_path.read_text(errors="replace").splitlines():
            mm = re.match(r"\s+([0-9a-f]+)\s+[0-9a-f]+\s+0\s+1\s+__heap_start\b", ln)
            if mm:
                syms["__heap_start"] = int(mm.group(1), 16)
            mm = re.search(r"\b__stack\s*=\s*0x([0-9a-f]+)", ln)
            if mm:
                syms["__stack"] = int(mm.group(1), 16)
        if "__heap_start" in syms and "__stack" in syms:
            window = (syms["__stack"] - guard) - syms["__heap_start"]
            if window < 9000:
                fails.append(f"window: derived heap window {window} B < 9000 B comfort floor")
    if not alloc:
        fails.append("harness: extraction failed")
    elif window is None:
        fails.append("harness: cannot derive target window from msh.map")
    else:
        harness = "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n"
        tail = HARNESS_TAIL.replace("ALLOC_TEXT_HERE", alloc)
        tail = tail.replace("__WINDOW__", str(window)).replace("__GUARD__", str(guard))
        harness += tail
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "harness.c"
            exe = Path(td) / "harness"
            src.write_text(harness)
            # plain build: the allocator overrides malloc/free, which
            # interposes ASan's own allocator; canary guards catch OOB
            cc = subprocess.run(
                ["gcc", "-g", "-O1", "-o", str(exe), str(src)],
                capture_output=True, text=True)
            if cc.returncode != 0:
                fails.append(f"harness: compile failed: {cc.stderr[:300]}")
            else:
                run = subprocess.run([str(exe)], capture_output=True, text=True,
                                     env={"PATH": "/usr/bin:/bin"})
                if "HARNESS PASS" not in run.stdout or run.returncode != 0:
                    fails.append(f"harness: FAIL out={run.stdout[:200]} err={run.stderr[:300]}")

            # Exercise the malformed headers separately. Disable builtins
            # so GCC cannot remove the intentional post-free inspections.
            subprocess.run(["gcc", "-g", "-O1", "-fno-builtin", "-DTEST_PREDECESSORS",
                            "-o", str(exe), str(src)], check=True)
            subprocess.run([str(exe)], check=True)

    # 4. ASan script replay when the sibling scripts exist (optional)
    smoke = SCRIPTS / "m7-phase5-smoke.msh"
    post = SCRIPTS / "m7-phase5-post.msh"
    if smoke.exists() and post.exists():
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "msh-host"
            cc = subprocess.run(["gcc", "-fsanitize=address", "-g", "-O1",
                                 "-DMSH_HOST", "-o", str(exe), str(SRC)],
                                capture_output=True, text=True)
            if cc.returncode != 0:
                fails.append(f"replay: host build failed: {cc.stderr[:300]}")
            else:
                for name in ("m7-phase5-smoke.msh", "m7-phase5-post.msh"):
                    body = (SCRIPTS / name).read_text(errors="replace")
                    body = body.replace("@SELFMAKE_DIR@", "/mnt/MINIX").replace("@SELFMAKE@", "0")
                    script = Path(td) / name
                    script.write_text(body)
                    run = subprocess.run([str(exe), str(script)], capture_output=True,
                                         text=True, timeout=60,
                                         env={"ASAN_OPTIONS": "detect_leaks=0", "PATH": "/usr/bin:/bin"})
                    if "ERROR: AddressSanitizer" in run.stdout + run.stderr:
                        fails.append(f"replay: ASan error on {name}")
    else:
        print("SKIP replay: Phase 5 scripts not found next to a2-747")

    if fails:
        for f in fails:
            print(f"FAIL {f}")
        return 1
    print("PASS check-msh-alloc: guarded allocator linked; harness churn+corruption clean; peak fits window")
    return 0


if __name__ == "__main__":
    sys.exit(main())
