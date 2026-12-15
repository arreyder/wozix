/* Host test that drives iotop's real main() path (A2-640).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L
 *       -I sdk/maux/include -I apps/maux
 *       apps/maux/obs_iotop_main_test.c apps/maux/iotop.c -o obs_iotop_main_test
 *
 * iotop.c is linked unchanged (its main() was factored into iotop_run();
 * only the three maux_* entry points below are stubbed, against the
 * test-double headers in apps/maux/test-double/ (exact-width mirrors of
 * the target SDK types; the real SDK <unistd.h> cannot coexist with host
 * libc). Each run redirects
 * stdout into a memstream, calls iotop_run() with scripted -b -n args, and
 * compares the whole output byte for byte. On 0bfb4e0 the first sample
 * reads uninitialised stack, so run 1 fails; after the F1 fix all pass.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <kstat.h>

int iotop_run(int argc, char *argv[]);

/* --- scripted SYS_KSTAT ----------------------------------------------- */
#define MAX_EPOCH 4
static struct maux_kstat_sys g_sys[MAX_EPOCH];
static struct maux_kstat_proc g_proc[MAX_EPOCH][48];
static int g_nsys, g_isys;
static int g_nepoch;
static long g_nproc_calls;
static int g_epoch;             /* sample opened by the op-2 mask */
static int g_mask_unavailable;  /* model a pre-0023 kernel */

static void sys_epoch(int k, unsigned long ticks, unsigned long idle,
                      unsigned long kern, unsigned long switches,
                      unsigned long syscalls, unsigned long mr,
                      unsigned long mw, unsigned long pr, unsigned long pw)
{
    memset(&g_sys[k], 0, sizeof g_sys[k]);
    g_sys[k].ticks = ticks;
    g_sys[k].idle_ticks = idle;
    g_sys[k].kern_ticks = kern;
    g_sys[k].switches = switches;
    g_sys[k].syscalls = syscalls;
    g_sys[k].mli_reads = mr;
    g_sys[k].mli_writes = mw;
    g_sys[k].pipe_reads = pr;
    g_sys[k].pipe_writes = pw;
    g_sys[k].banks_total = 64;
    g_sys[k].banks_free = 8;
    g_sys[k].banks_lazy = 2;
    g_sys[k].pool_total = 16;
    g_sys[k].pool_free = 4;
    g_sys[k].oft_used = 3;
    g_sys[k].oft_max = 16;
    g_sys[k].pipes_used = 1;
    g_sys[k].pipes_max = 8;
}

static void proc_slot(int k, int slot, unsigned char pid, unsigned char state,
                      unsigned char bank, unsigned long cpu, unsigned char fds,
                      unsigned char brk, unsigned char wchan)
{
    g_proc[k][slot].pid = pid;
    g_proc[k][slot].state = state;
    g_proc[k][slot].bank = bank;
    g_proc[k][slot].parent = 1;
    g_proc[k][slot].wchan = wchan;
    g_proc[k][slot].brk_pages = brk;
    g_proc[k][slot].open_fds = fds;
    g_proc[k][slot].cpu_ticks = cpu;
}

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    if (g_isys >= g_nsys)
        return -1;
    *out = g_sys[g_isys++];
    return 0;
}

int maux_kstat_proc(unsigned char slot, struct maux_kstat_proc *out)
{
    int epoch;

    if (slot >= 48)
        return -1;
    ++g_nproc_calls;
    if (g_mask_unavailable)
        epoch = (int)((g_nproc_calls - 1) / 48);   /* pre-0023 model */
    else if (g_epoch > 0)
        epoch = g_epoch - 1;                       /* the open sample */
    else
        return -1;
    if (epoch >= g_nepoch)
        return -1;
    *out = g_proc[epoch][slot];
    return 0;
}

/* A2-1103: the op-2 mask opens a sample; op 1 then serves that sample.
 * g_mask_unavailable models a kernel without the op (ENOSYS), where
 * iotop keeps its per-slot op-1 scan. */
int maux_kstat_mask(struct maux_kstat_mask *out)
{
    int i;

    if (g_mask_unavailable || g_epoch >= g_nepoch)
        return -1;
    memset(out, 0, sizeof *out);
    for (i = 0; i < 48; i++) {
        if (g_proc[g_epoch][i].state != MAUX_PCB_UNUSED) {
            out->bits[i >> 3] |= (uint8_t)(1u << (i & 7));
            out->count++;
        }
    }
    g_epoch++;
    return 0;
}


/* Pacing never waits in the test: samples advance back to back. */
int maux_poll(unsigned char mask, unsigned long deadline)
{
    (void)mask;
    (void)deadline;
    return 0;
}

/* --- harness ------------------------------------------------------------ */
static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

/* Run iotop_run() with stdout captured; returns a malloc'd buffer. A
 * tmpfile (real fd, unlike a memstream) is dup2'd onto fd 1. */
static char *run_cap(int argc, char *argv[], int *rc)
{
    FILE *cap = tmpfile();
    int saved, r;
    long len;
    char *out;

    if (!cap) {
        printf("FAIL: tmpfile\n");
        exit(1);
    }
    fflush(stdout);
    saved = dup(1);
    if (saved < 0 || dup2(fileno(cap), 1) < 0) {
        printf("FAIL: stdout redirect\n");
        exit(1);
    }
    r = iotop_run(argc, argv);
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    if (fseek(cap, 0, SEEK_END) != 0) {
        printf("FAIL: capture seek\n");
        exit(1);
    }
    len = ftell(cap);
    rewind(cap);
    out = malloc((size_t)len + 1u);
    if (!out) {
        printf("FAIL: capture alloc\n");
        exit(1);
    }
    if (len > 0 && fread(out, 1, (size_t)len, cap) != (size_t)len) {
        printf("FAIL: capture read\n");
        exit(1);
    }
    out[len] = '\0';
    fclose(cap);
    if (rc)
        *rc = r;
    return out;
}

static void script_common(void)
{
    /* Epochs 0-1 == since-boot totals: main() snapshots prev then cur
     * before the first sample, and the first row shows the cur copy. */
    sys_epoch(0, 120, 30, 12, 10, 600, 60, 16, 6, 12);
    sys_epoch(1, 120, 30, 12, 10, 600, 60, 16, 6, 12);
    proc_slot(0, 0, 3, 2, 3, 90, 3, 4, 0);
    proc_slot(0, 1, 7, 3, 5, 30, 2, 0, 18);
    g_nsys = 2;
    g_nepoch = 1;
    g_isys = 0;
    g_nproc_calls = 0;
    g_epoch = 0;
    g_mask_unavailable = 0;
}

static void expect_run(const char *what, int argc, char *argv[], const char *want)
{
    char *got;
    int rc = -1;

    got = run_cap(argc, argv, &rc);
    if (rc != 0) {
        printf("FAIL: %s (rc=%d)\n", what, rc);
        ++checks;
        ++fails;
    } else if (strcmp(got, want) != 0) {
        printf("FAIL: %s\n--- got ---\n%s--- want ---\n%s---\n", what, got, want);
        ++checks;
        ++fails;
    } else {
        check(1, what);
    }
    free(got);
}

int main(void)
{
    char a0[] = "iotop";
    char a1[] = "-b";
    char a2[] = "-n";
    char a3[] = "1";
    char a4[] = "2";
    char a5[] = "3";
    char *av1[] = { a0, a1, a2, a3 };
    char *av2[] = { a0, a1, a2, a4 };
    char *av3[] = { a0, a1, a2, a5 };

    /* -b -n 1: one totals sample, two new processes. */
    const char *want_n1 =
        "t=2.00s cpu 1% user 0% sys 0% idle  disk r/w 30.00/8.00  pipe r/w 3.00/6.00  syscalls/s 300.00  switches/s 5.00  banks 8/64 free (lazy 2, pool 4/16)  oft 3/16  pipes 1/8\n"
        "  pid st bk  %cpu cpu      d_cpu   fds brk wchan\n"
        "  3* run bk3  75%  cpu 1.50s d 1.50s  fds 3  brk 4  w 0\n"
        "  7* blk bk5  25%  cpu 0.50s d 0.50s  fds 2  brk 0  w 18\n"
        "  2 process(es); a * marks one that appeared this interval; op 1 has no per-process syscall counter\n";
    script_common();
    expect_run("main: -b -n 1 exact output", 4, av1, want_n1);

    /* A2-1103: the same run with op 2 unavailable (a pre-0023 kernel)
     * keeps the per-slot op-1 scan and must print the same bytes. */
    script_common();
    g_mask_unavailable = 1;
    expect_run("main: -b -n 1 fallback (no op 2)", 4, av1, want_n1);

    /* -b -n 2: second sample deltas; pid 7 exits, pid 9 appears. */
    script_common();
    sys_epoch(2, 180, 90, 18, 13, 900, 90, 24, 9, 18);
    proc_slot(1, 0, 3, 2, 3, 150, 3, 4, 0);
    proc_slot(1, 1, 9, 1, 4, 12, 0, 0, 0);
    g_nsys = 3;
    g_nepoch = 2;
    expect_run(
        "main: -b -n 2 exact output", 4, av2,
        "t=2.00s cpu 1% user 0% sys 0% idle  disk r/w 30.00/8.00  pipe r/w 3.00/6.00  syscalls/s 300.00  switches/s 5.00  banks 8/64 free (lazy 2, pool 4/16)  oft 3/16  pipes 1/8\n"
        "  pid st bk  %cpu cpu      d_cpu   fds brk wchan\n"
        "  3* run bk3  75%  cpu 1.50s d 1.50s  fds 3  brk 4  w 0\n"
        "  7* blk bk5  25%  cpu 0.50s d 0.50s  fds 2  brk 0  w 18\n"
        "  2 process(es); a * marks one that appeared this interval; op 1 has no per-process syscall counter\n"
        "t=1.00s cpu 0% user 0% sys 1% idle  disk r/w 30.00/8.00  pipe r/w 3.00/6.00  syscalls/s 300.00  switches/s 3.00  banks 8/64 free (lazy 2, pool 4/16)  oft 3/16  pipes 1/8\n"
        "  pid st bk  %cpu cpu      d_cpu   fds brk wchan\n"
        "  3  run bk3  100%  cpu 2.50s d 1.00s  fds 3  brk 4  w 0\n"
        "  9* rdy bk4  20%  cpu 0.20s d 0.20s  fds 0  brk 0  w 0\n"
        "  2 process(es); a * marks one that appeared this interval; op 1 has no per-process syscall counter\n");

    /* -b -n 3: third sample wraps the syscall counter (saturates, then the
     * exact 48-tick delta). */
    script_common();
    sys_epoch(2, 180, 90, 18, 13, 0xFFFFFFF0UL, 90, 24, 9, 18);
    proc_slot(1, 0, 3, 2, 3, 150, 3, 4, 0);
    proc_slot(1, 1, 9, 1, 4, 12, 0, 0, 0);
    sys_epoch(3, 240, 120, 24, 16, 0x20UL, 120, 32, 12, 24);
    proc_slot(2, 0, 3, 2, 3, 210, 3, 4, 0);
    proc_slot(2, 1, 9, 1, 4, 24, 0, 0, 0);
    g_nsys = 4;
    g_nepoch = 3;
    expect_run(
        "main: -b -n 3 exact output (wrap)", 4, av3,
        "t=2.00s cpu 1% user 0% sys 0% idle  disk r/w 30.00/8.00  pipe r/w 3.00/6.00  syscalls/s 300.00  switches/s 5.00  banks 8/64 free (lazy 2, pool 4/16)  oft 3/16  pipes 1/8\n"
        "  pid st bk  %cpu cpu      d_cpu   fds brk wchan\n"
        "  3* run bk3  75%  cpu 1.50s d 1.50s  fds 3  brk 4  w 0\n"
        "  7* blk bk5  25%  cpu 0.50s d 0.50s  fds 2  brk 0  w 18\n"
        "  2 process(es); a * marks one that appeared this interval; op 1 has no per-process syscall counter\n"
        "t=1.00s cpu 0% user 0% sys 1% idle  disk r/w 30.00/8.00  pipe r/w 3.00/6.00  syscalls/s 42949672.95  switches/s 3.00  banks 8/64 free (lazy 2, pool 4/16)  oft 3/16  pipes 1/8\n"
        "  pid st bk  %cpu cpu      d_cpu   fds brk wchan\n"
        "  3  run bk3  100%  cpu 2.50s d 1.00s  fds 3  brk 4  w 0\n"
        "  9* rdy bk4  20%  cpu 0.20s d 0.20s  fds 0  brk 0  w 0\n"
        "  2 process(es); a * marks one that appeared this interval; op 1 has no per-process syscall counter\n"
        "t=1.00s cpu 0% user 0% sys 0% idle  disk r/w 30.00/8.00  pipe r/w 3.00/6.00  syscalls/s 48.00  switches/s 3.00  banks 8/64 free (lazy 2, pool 4/16)  oft 3/16  pipes 1/8\n"
        "  pid st bk  %cpu cpu      d_cpu   fds brk wchan\n"
        "  3  run bk3  100%  cpu 3.50s d 1.00s  fds 3  brk 4  w 0\n"
        "  9  rdy bk4  20%  cpu 0.40s d 0.20s  fds 0  brk 0  w 0\n"
        "  2 process(es); a * marks one that appeared this interval; op 1 has no per-process syscall counter\n");

    printf("iotop_main_test: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
