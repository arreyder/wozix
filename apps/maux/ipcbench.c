/* ipcbench: measure maux interprocess and cross-bank costs that decide
 * where native networking can live (docs/integration/netd-evaluation.md).
 *
 *   ipcbench pingpong N    N one-byte round trips over two pipes (fork)
 *   ipcbench bulk KB       KB kilobytes through one pipe, 256-byte writes
 *   ipcbench pool KB       KB kilobytes written then read through SYS_POOL
 *   ipcbench spin SEC      busy loop for SEC seconds (competing CPU load)
 *
 * Times are kernel 60 Hz ticks (maux_tick); one tick is ~17,030 cycles.
 * Output lines start with "IPC " for the emulator post-check. */
#include <bankmem.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned long ticks(void)
{
    struct maux_tickinfo t;
    if (maux_tick(&t) != 0) return 0;
    return t.ticks;
}

static void report(const char *what, unsigned long n, unsigned long t, const char *unit)
{
    /* microseconds per unit at 60 Hz: t * 16667 / n, kept in 32 bits */
    unsigned long per = n ? (t * 16667UL) / n : 0;
    printf("IPC %s n=%lu ticks=%lu us_per_%s=%lu\n", what, n, t, unit, per);
}

static int pingpong(unsigned long n)
{
    int a[2], b[2];
    char c = 'x';
    unsigned long i, t0;
    pid_t p;
    if (pipe(a) || pipe(b)) return 1;
    p = fork();
    if (p < 0) return 1;
    if (p == 0) {
        close(a[1]); close(b[0]);
        while (read(a[0], &c, 1) == 1) write(b[1], &c, 1);
        _exit(0);
    }
    close(a[0]); close(b[1]);
    t0 = ticks();
    for (i = 0; i < n; ++i) {
        if (write(a[1], &c, 1) != 1 || read(b[0], &c, 1) != 1) return 1;
    }
    report("pingpong", n, ticks() - t0, "roundtrip");
    close(a[1]);
    waitpid(p, 0, 0);
    return 0;
}

static unsigned char buf[256];

static int bulk(unsigned long kb)
{
    int a[2];
    unsigned long i, total = kb * 1024UL, got = 0, t0;
    pid_t p;
    if (pipe(a)) return 1;
    p = fork();
    if (p < 0) return 1;
    if (p == 0) {
        close(a[0]);
        unsigned long wrote = 0, shorts = 0;
        memset(buf, 0x55, sizeof buf);
        for (i = 0; i < total; i += sizeof buf) {
            int w = write(a[1], buf, sizeof buf);
            if (w > 0) wrote += (unsigned)w;
            if (w != (int)sizeof buf) ++shorts;
        }
        printf("IPC pipewriter wrote=%lu short_writes=%lu\n", wrote, shorts);
        _exit(0);
    }
    close(a[1]);
    t0 = ticks();
    for (;;) {
        int r = read(a[0], buf, sizeof buf);
        if (r <= 0) break;
        got += (unsigned)r;
    }
    report("pipebulk", got, ticks() - t0, "byte");
    waitpid(p, 0, 0);
    return got == total ? 0 : 1;
}

static int pool(unsigned long kb)
{
    unsigned long total = kb * 1024UL, off, t0, t1;
    bm_handle h = bm_alloc(total);
    if (h < 0) {
        printf("IPC pool unavailable\n");
        return 0;
    }
    memset(buf, 0xA5, sizeof buf);
    t0 = ticks();
    for (off = 0; off < total; off += sizeof buf) bm_write(h, off, buf, sizeof buf);
    t1 = ticks();
    report("poolwrite", total, t1 - t0, "byte");
    for (off = 0; off < total; off += sizeof buf) bm_read(h, off, buf, sizeof buf);
    report("poolread", total, ticks() - t1, "byte");
    bm_free(h);
    return 0;
}

static int spin(unsigned long sec)
{
    unsigned long end = ticks() + sec * 60UL;
    volatile unsigned long n = 0;
    while (ticks() < end) ++n;
    printf("IPC spin done loops=%lu\n", (unsigned long)n);
    return 0;
}

int main(int argc, char **argv)
{
    unsigned long n;
    if (argc < 3) {
        fputs("usage: ipcbench pingpong|bulk|pool|spin N\n", stderr);
        return 2;
    }
    n = strtoul(argv[2], 0, 10);
    if (!strcmp(argv[1], "pingpong")) return pingpong(n);
    if (!strcmp(argv[1], "bulk")) return bulk(n);
    if (!strcmp(argv[1], "pool")) return pool(n);
    if (!strcmp(argv[1], "spin")) return spin(n);
    return 2;
}
