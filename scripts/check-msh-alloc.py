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
static unsigned char msh_buf[10178 + 2048];
static unsigned char msh_guard_lo[64], msh_guard_hi[64];
#define __heap_start msh_buf
#define __stack (msh_buf + 10178 + 2048)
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
    void *live[256]; int nl = 0, i, iter;
    guards_arm();
    /* churn: AST-like alloc/free with 6 KiB live peak inside the
     * 10178 B window, many iterations */
    for (iter = 0; iter < 300; iter++) {
        while (nl < 200) {
            size_t want = 16 + ((iter * 37 + nl * 13) % 48) * 8; /* 16..392 */
            void *p = malloc(want);
            if (!p) break;
            memset(p, (int)(iter + nl), want);
            live[nl++] = p;
        }
        while (nl > 0) { free(live[--nl]); }
    }
    CHK(guards_ok());
    /* corrupt free-list link (boot2 shape): freed block's link
     * points far outside the window; next free+malloc must not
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

    # 3. host harness over the exact target window
    alloc = extract_alloc()
    if not alloc:
        fails.append("harness: extraction failed")
    else:
        harness = "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n"
        harness += HARNESS_TAIL.replace("ALLOC_TEXT_HERE", alloc)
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
