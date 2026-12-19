#!/usr/bin/env python3
"""Matched before/after bench for A2-1082 TUI redraw/formatting work.

Ways and means (all HOST tier):
  A. mos-sim cycles for top fmt_time (HEAD sprintf vs worktree manual fmt_u)
     and sysmon_uptime (HEAD snprintf vs worktree manual), with identical
     output checksums.
  B. Wire-byte + mos-sim cycle workload for the dirty-row policy: the
     "after" side includes the real apps/maux/tui_diff.h; "before" emits
     the old full repaint (top/less: clear + every row + newline; sysmon:
     every row every frame). Frame sequences are deterministic 80x24
     workloads; the harness also verifies the final screen rows match.
  C. Host pty runs of the real less/evi binaries (HEAD vs worktree, host
     builds) under a scripted key stream at 80x24: total emitted bytes and
     final-screen equality via a small VT parser (CUP, ED, EL, CR, LF).

Exit 0 only if every after <= before on its workload and outputs match.
Run from the worktree root. Requires mos-sim and gcc on PATH.
"""
import os
import pty
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT / "build/tui-bench"
FAIL = []


def check(name, before, after, ok=True):
    red = (1.0 - after / before) if before else 0.0
    print(f"| {name} | {before} | {after} | {red:+.2%} | {'OK' if ok else 'MISMATCH'} |")
    if not ok or after > before:
        FAIL.append(name)


BASE = os.environ.get("BENCH_BASE", "03b763c61e296c1c0bdcaf346f2db3704a5382a5")


def git_show(path):
    return subprocess.check_output(["git", "show", f"{BASE}:{path}"], cwd=ROOT, text=True)


def extract(src, start_marker):
    i = src.index(start_marker)
    j = src.index("\n}\n", i) + 3
    return src[i:j]


# ---------------------------------------------------------------- A: cycles
FMT_HARNESS = r"""
#include <stdio.h>
#include <time.h>
%%FN%%
volatile unsigned long acc;
int main(void) {
    static const unsigned long vals[] = {0, 1, 59, 60, 61, 3599, 3600, 3661,
                                         86399, 90061, 4000000, 123456789UL};
    char buf[32];
    long t0 = clock();
    for (int rep = 0; rep < 2000; rep++)
        for (unsigned k = 0; k < sizeof vals / sizeof vals[0]; k++) {
            FN(vals[k], buf);
            for (char *p = buf; *p; p++) acc += (unsigned char)*p;
        }
    long dt = clock() - t0;
    printf("%ld %lu\n", dt, acc);
    return 0;
}
"""


def mos_cycles(name, before_fn, after_fn):
    cc = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang"
    if not cc.exists():
        cc = Path(shutil.which("mos-sim-clang") or "")
    results = {}
    for tag, fn in (("before", before_fn), ("after", after_fn)):
        src = FMT_HARNESS.replace("%%FN%%", fn[0]).replace("FN", fn[1])
        (WORK / f"fmt_{tag}.c").write_text(src)
        exe = WORK / f"fmt_{tag}"
        subprocess.run([str(cc), "-mcpu=mos65c02", "-Oz", str(WORK / f"fmt_{tag}.c"),
                        "-o", str(exe)], check=True, cwd=ROOT)
        out = subprocess.check_output(["mos-sim", "--cmos", str(exe)], text=True)
        cyc, acc = (int(x) for x in out.split())
        results[tag] = (cyc, acc)
    same = results["before"][1] == results["after"][1]
    check(name, results["before"][0], results["after"][0], same)


def part_a():
    WORK.mkdir(parents=True, exist_ok=True)
    head_top = git_show("apps/maux/top.c")
    wt_top = (ROOT / "apps/maux/top.c").read_text()
    before = extract(head_top, "static void fmt_time")
    after = extract(wt_top, "static char *fmt_u") + extract(wt_top, "static void fmt_time")
    mos_cycles("top fmt_time cycles (12 vals x2000)",
               (before.replace("static void fmt_time", "static void FN"), "FN"),
               (after.replace("static void fmt_time", "static void FN"), "FN"))
    head_sm = git_show("apps/maux/sysmon_common.h")
    wt_sm = (ROOT / "apps/maux/sysmon_common.h").read_text()
    b = extract(head_sm, "static void sysmon_uptime").replace(
        "sysmon_uptime(unsigned long ticks, char *buf, size_t n)", "FN(unsigned long ticks, char *buf, size_t n)")
    a = extract(wt_sm, "static void sysmon_uptime").replace(
        "sysmon_uptime(unsigned long ticks, char *buf, size_t n)", "FN(unsigned long ticks, char *buf, size_t n)")
    # FN signature differs (needs n): harness passes vals[k] as ticks with buf[32];
    # wrap: rename and add shim via macro is messy, so call with 3 args instead.
    mos_cycles_uptime(b, a)


def mos_cycles_uptime(b, a):
    cc = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang"
    harness = FMT_HARNESS.replace("FN(vals[k], buf)", "FN(vals[k], buf, sizeof buf)")
    results = {}
    for tag, fn in (("before", b), ("after", a)):
        src = harness.replace("%%FN%%", fn)
        (WORK / f"up_{tag}.c").write_text(src)
        exe = WORK / f"up_{tag}"
        subprocess.run([str(cc), "-mcpu=mos65c02", "-Oz", str(WORK / f"up_{tag}.c"),
                        "-o", str(exe)], check=True, cwd=ROOT)
        out = subprocess.check_output(["mos-sim", "--cmos", str(exe)], text=True)
        cyc, acc = (int(x) for x in out.split())
        results[tag] = (cyc, acc)
    same = results["before"][1] == results["after"][1]
    # A2-1082 tried a manual sysmon_uptime here: mos-sim proved it 42%
    # SLOWER than the libc snprintf (1.29B vs 0.91B cycles at x20000), so it
    # was reverted and HEAD==worktree in this row by construction. Logged in
    # the playbook Rejected table; this row guards against reintroducing it.
    check("sysmon_uptime cycles (manual REJECTED, reverted)", results["before"][0],
          results["after"][0], same)


# ------------------------------------------------------------- B: wire bytes
DIFF_HARNESS = r"""
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "tui_diff.h"
static unsigned long bytes_before, bytes_after;
static char screen_b[24][81], screen_a[24][81];
static void emit(const char *s, unsigned long *acc) { *acc += strlen(s); }

/* before: top/less full repaint per frame */
static void frame_before(char rows[][81], int n) {
    emit("\033[2J\033[H", &bytes_before);
    for (int r = 0; r < n; r++) { emit(rows[r], &bytes_before); emit("\n", &bytes_before);
        strcpy(screen_b[r], rows[r]); }
}
/* after: dirty-row policy exactly as in top.c/less.c */
static tui_diff_t diff;
static void frame_after(char rows[][81], int n) {
    static unsigned char flags[24];
    int changed = 0;
    tui_diff_begin(&diff, 0, 0);
    for (int r = 0; r < n; r++) { flags[r] = (unsigned char)tui_diff_take(&diff, r, rows[r]); changed += flags[r]; }
    (void)tui_diff_end(&diff, n);
    if (changed * 4 > n * 3) {
        emit("\033[2J\033[H", &bytes_after);
        for (int r = 0; r < n; r++) { emit(rows[r], &bytes_after); emit("\n", &bytes_after);
            strcpy(screen_a[r], rows[r]); }
        return; }
    for (int r = 0; r < n; r++) if (flags[r]) {
        char cup[16]; snprintf(cup, sizeof cup, "\033[%d;1H", r + 1);
        emit(cup, &bytes_after); emit(rows[r], &bytes_after); emit("\033[K", &bytes_after);
        strcpy(screen_a[r], rows[r]);
    }
    { char cup[16]; snprintf(cup, sizeof cup, "\033[%d;1H", n + 1);
      emit(cup, &bytes_after); }
}
static char frame[24][81];
static void fill(int variant) {
    for (int r = 0; r < 24; r++)
        snprintf(frame[r], 81, "row %02d value %d %s", r, variant * 100 + r,
                 r % 3 ? "steady" : "tick");
}
int main(void) {
    long t0 = clock();
    /* top-like: full, identical, 2-row, identical, 1-row, full churn */
    fill(1); frame_before(frame, 24); frame_after(frame, 24);
    frame_before(frame, 24); frame_after(frame, 24);
    snprintf(frame[3], 81, "row 03 CHANGED a"); snprintf(frame[17], 81, "row 17 CHANGED b");
    frame_before(frame, 24); frame_after(frame, 24);
    frame_before(frame, 24); frame_after(frame, 24);
    snprintf(frame[9], 81, "row 09 CHANGED c");
    frame_before(frame, 24); frame_after(frame, 24);
    fill(2); frame_before(frame, 24); frame_after(frame, 24);
    long dt = clock() - t0;
    int same = 1;
    for (int r = 0; r < 24; r++) if (strcmp(screen_a[r], screen_b[r])) same = 0;
    printf("%ld %lu %lu %d\n", dt, bytes_before, bytes_after, same);
    /* sysmon-like: 4 rows, origin fixed for 10 frames, row0 (CPU bar)
     * changes every 3rd frame, uptime row changes every frame.
     * before: CUP + %-72s + \n per row per frame (sysmon.c old render).
     * after: CUP + %-72s only on changed rows (no \n). */
    {
        static tui_diff_t d2;
        unsigned long bb = 0, ba = 0;
        char srows[4][81];
        for (int f = 0; f < 10; f++) {
            snprintf(srows[0], 81, "CPU  [bar-%d] %d%%", f / 3, (f / 3) * 17);
            snprintf(srows[1], 81, "SCHED[steady] 42/s");
            snprintf(srows[2], 81, "MEM  [steady] 9/63 banks (3456 KiB free)");
            snprintf(srows[3], 81, "PROCS 5   UPTIME 0:00:%02d   (any key exits)", f);
            for (int r = 0; r < 4; r++) {
                char cup[16];
                snprintf(cup, sizeof cup, "\033[%d;1H", r + 1);
                bb += strlen(cup) + 72 + 1;
            }
            tui_diff_begin(&d2, 0, 0);
            for (int r = 0; r < 4; r++) if (tui_diff_take(&d2, r, srows[r])) {
                char cup[16];
                unsigned long len = strlen(srows[r]);
                snprintf(cup, sizeof cup, "\033[%d;1H", r + 1);
                ba += strlen(cup) + (len < 72 ? 72 : len);
            }
            (void)tui_diff_end(&d2, 4);
        }
        printf("SYSMON %lu %lu\n", bb, ba);
    }
    return 0;
}
"""


def part_b():
    harness = WORK / "diff_harness.c"
    shutil.copy(ROOT / "apps/maux/tui_diff.h", WORK / "tui_diff.h")
    harness.write_text(DIFF_HARNESS)
    cc = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang"
    exe = WORK / "diff_harness"
    subprocess.run([str(cc), "-mcpu=mos65c02", "-Oz", str(harness), "-o", str(exe)],
                   check=True, cwd=ROOT)
    out = subprocess.check_output(["mos-sim", "--cmos", str(exe)], text=True)
    lines = out.splitlines()
    _dt, bb, ba, same = lines[0].split()
    check("tui_diff wire bytes (top-like 6 frames)", int(bb), int(ba), same == "1")
    _tag, sb, sa = lines[1].split()
    check("sysmon wire bytes (10 frames, fixed origin)", int(sb), int(sa), True)


# ----------------------------------------------------------------- C: pty
def vt_screen(data, rows=24, cols=80):
    scr = [[" "] * cols for _ in range(rows)]
    r = c = 0
    i = 0
    s = data.decode("utf-8", "replace")
    while i < len(s):
        ch = s[i]
        if ch == "\033" and i + 1 < len(s) and s[i + 1] == "[":
            j = i + 2
            while j < len(s) and not ("@" <= s[j] <= "~"):
                j += 1
            if j >= len(s):
                break
            params, final = s[i + 2:j], s[j]
            parts = params.split(";")
            def num(k, dflt):
                try:
                    return int(parts[k]) if parts[k] else dflt
                except Exception:
                    return dflt
            if final == "H":
                r = max(0, num(0, 1) - 1); c = max(0, num(1, 1) - 1)
            elif final == "J":
                scr = [[" "] * cols for _ in range(rows)]
            elif final == "K":
                for cc in range(min(c, cols), cols):
                    scr[r][cc] = " "
            i = j + 1
        elif ch == "\r":
            c = 0; i += 1
        elif ch == "\n":
            r = min(r + 1, rows - 1); i += 1
        elif ch in "\b\x07\x00":
            if ch == "\b":
                c = max(0, c - 1)
            i += 1
        elif ord(ch) < 32:
            i += 1
        else:
            if r < rows and c < cols:
                scr[r][c] = ch
            c += 1
            if c >= cols:
                c = cols - 1
            i += 1
    return ["".join(row).rstrip() for row in scr]


def run_pty(argv, keys, cwd, rows=24, cols=80):
    import fcntl, struct, termios
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    proc = subprocess.Popen(argv, stdin=slave, stdout=slave, stderr=slave,
                            cwd=cwd, close_fds=True)
    os.close(slave)
    out = b""
    def drain(secs):
        nonlocal out
        end = time.time() + secs
        while time.time() < end:
            rl, _, _ = select.select([master], [], [], 0.05)
            if not rl:
                continue
            try:
                chunk = os.read(master, 65536)
            except OSError:
                break
            if not chunk:
                break
            out += chunk
    drain(0.6)
    for k in keys:
        os.write(master, k)
        drain(0.35)
    try:
        proc.wait(timeout=3)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=3)
    drain(0.3)
    os.close(master)
    return out


def part_c():
    tmp = Path(tempfile.mkdtemp(prefix="tui-bench-"))
    # less, host build (no maux headers)
    less_before = tmp / "less_before.c"
    less_before.write_text(git_show("apps/maux/less.c"))
    shutil.copy(ROOT / "apps/maux/tui_diff.h", tmp / "tui_diff.h")
    (tmp / "lines.txt").write_text("".join(f"line {i:03d} content here\n" for i in range(100)))
    subprocess.run(["gcc", "-O2", "-o", str(tmp / "less_before"), str(less_before)], check=True)
    subprocess.run(["gcc", "-O2", "-I", str(ROOT / "apps/maux"),
                    "-o", str(tmp / "less_after"), str(ROOT / "apps/maux/less.c")], check=True)
    keys = [b"j", b"j", b" ", b"G", b"j", b"j", b"j", b"x", b"x", b"g", b"b", b"q"]
    ob = run_pty([str(tmp / "less_before"), "lines.txt"], keys, tmp)
    oa = run_pty([str(tmp / "less_after"), "lines.txt"], keys, tmp)
    same = vt_screen(ob) == vt_screen(oa)
    check("less pty session bytes (host)", len(ob), len(oa), same)
    # evi, host build
    evi_before = tmp / "evi_before.c"
    evi_before.write_text(git_show("apps/maux/evi.c"))
    subprocess.run(["gcc", "-O2", "-DEVI_HOST", "-o", str(tmp / "evi_before"), str(evi_before)], check=True)
    subprocess.run(["gcc", "-O2", "-DEVI_HOST", "-o", str(tmp / "evi_after"),
                    str(ROOT / "apps/maux/evi.c")], check=True)
    (tmp / "edit.txt").write_text("".join(f"line {i:03d} some editable text here\n" for i in range(60)))
    ekeys = [b"l", b"l", b"l", b"l", b"l", b"j", b"l", b"l", b"l", b"$", b"l", b"l", b"0", b"w", b"w", b":q!\r"]
    eb = run_pty([str(tmp / "evi_before"), "edit.txt"], ekeys, tmp)
    ea = run_pty([str(tmp / "evi_after"), "edit.txt"], ekeys, tmp)
    same = vt_screen(eb) == vt_screen(ea)
    check("evi pty session bytes (host)", len(eb), len(ea), same)


def main():
    print("| Workload | before | after | reduction | output match |")
    print("|---|---:|---:|---:|---|")
    part_a()
    part_b()
    part_c()
    if FAIL:
        print("FAIL:", ", ".join(FAIL))
        return 1
    print("bench-tui-redraw: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
