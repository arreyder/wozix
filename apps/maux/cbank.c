/* Data-pool test (sdk/maux/include/bankmem.h, kernel SYS_POOL from local
 * maux patch 0004). Run as `cbank N` where N is the pool size the bank
 * configuration should give (0 below 49 banks). Prints failures, a
 * throughput line, then "CBANK OK n" or "CBANK FAILED". `cbank child` is
 * the helper that exits still holding banks. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include "../../sdk/maux/include/bankmem.h"
#include "../../sdk/maux/include/maux.h"

static unsigned char bad, checks;
static unsigned char buf[2100], back[2100];

#define CHECK(c, what)                                                     \
    do {                                                                   \
        ++checks;                                                          \
        if (!(c)) {                                                        \
            printf("FAIL %s (errno %d)\n", what, errno);                   \
            bad = 1;                                                       \
        }                                                                  \
    } while (0)

static void fill(unsigned char *p, unsigned n, unsigned char seed)
{
    unsigned i;
    for (i = 0; i < n; ++i)
        p[i] = (unsigned char)(i * 7 + seed + (i >> 8));
}

int main(int argc, char *argv[])
{
    struct bm_stat st;
    bm_handle h1, h2, hs[BM_MAX_HANDLES];
    unsigned char want, n, i;
    int pid, status;
    unsigned long boundary;

    if (argc > 1 && !strcmp(argv[1], "child")) {
        bm_alloc(2 * BM_BANK_BYTES);    /* exits without freeing */
        return 0;
    }
    want = argc > 1 ? (unsigned char)atoi(argv[1]) : 0;
    CHECK(bm_stat(&st) == 0, "stat");
    CHECK(st.banks == want && st.free == want && st.mine == 0 && st.pages_per_bank == 190, "stat values");
    printf("pool: %u banks (%lu KiB), %u free\n", st.banks, st.banks * BM_BANK_BYTES / 1024, st.free);

    if (want == 0) {
        CHECK(bm_alloc(1) < 0 && errno == ENOMEM, "alloc with no pool -> ENOMEM");
        goto done;
    }

    /* integrity across a bank boundary */
    n = want >= 2 ? 2 : 1;
    h1 = bm_alloc(n * BM_BANK_BYTES);
    CHECK(h1 >= 0 && bm_size(h1) == n * BM_BANK_BYTES, "alloc");
    boundary = n == 2 ? BM_BANK_BYTES - 1000 : 100;
    fill(buf, sizeof buf, 3);
    CHECK(bm_write(h1, boundary, buf, sizeof buf) == 0, "write across a bank boundary");
    memset(back, 0, sizeof back);
    CHECK(bm_read(h1, boundary, back, sizeof back) == 0 && !memcmp(buf, back, sizeof buf), "read back");
    CHECK(bm_read(h1, bm_size(h1) - 10, back, 11) < 0 && errno == EINVAL, "read past end -> EINVAL");
    CHECK(bm_stat(&st) == 0 && st.mine == n && st.free == want - n, "stat after alloc");

    /* pool to pool */
    if (want > n) {
        h2 = bm_alloc(1);
        CHECK(h2 >= 0, "second alloc");
        CHECK(bm_copy(h2, 5000, h1, boundary, sizeof buf) == 0, "copy pool to pool");
        memset(back, 0, sizeof back);
        CHECK(bm_read(h2, 5000, back, sizeof back) == 0 && !memcmp(buf, back, sizeof buf), "copy contents");
        /* isolation: writing one allocation leaves the other alone */
        memset(back, 0x5A, 64);
        CHECK(bm_write(h2, 100, back, 64) == 0, "write second");
        memset(back, 0, sizeof back);
        CHECK(bm_read(h1, boundary, back, sizeof back) == 0 && !memcmp(buf, back, sizeof buf),
              "first allocation unchanged by writes to the second");
        CHECK(bm_free(h2) == 0, "free second");
    }

    /* kernel-side refusals */
    CHECK(maux_pool(2, 0, 0x0100, back, 16, 0) < 0 && errno == EINVAL, "pool address below $0200 refused");
    CHECK(maux_pool(2, 0, 0xBFF8, back, 16, 0) < 0 && errno == EINVAL, "range past $BFFF refused");
    CHECK(maux_pool(2, 200, 0x0200, back, 16, 0) < 0 && errno == EINVAL, "bad handle refused");
    CHECK(bm_read(99, 0, back, 1) < 0 && errno == EINVAL, "bad library handle");

    /* ownership: a forked child does not own the parent's banks */
    pid = fork();
    if (pid == 0)
        _exit(bm_read(h1, 0, back, 16) < 0 && errno == EINVAL ? 0 : 1);
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WEXITSTATUS(status) == 0,
          "child refused the parent's handle");

    /* throughput: 32 KiB each way, timed by the 60 Hz tick */
    {
        clock_t t0, t1, t2;
        unsigned k;
        unsigned long c0 = bm_syscalls();
        t0 = clock();
        for (k = 0; k < 16; ++k)
            bm_write(h1, (unsigned long)k * 2048, buf, 2048);
        t1 = clock();
        for (k = 0; k < 16; ++k)
            bm_read(h1, (unsigned long)k * 2048, back, 2048);
        t2 = clock();
        printf("32 KiB write %ld ticks, read %ld ticks, %lu syscalls\n",
               (long)(t1 - t0), (long)(t2 - t1), bm_syscalls() - c0);
    }
    CHECK(bm_free(h1) == 0, "free");
    CHECK(bm_free(h1) < 0 && errno == EINVAL, "double free refused");

    /* exhaust the pool, then give it all back */
    for (i = 0; i < BM_MAX_HANDLES; ++i)
        hs[i] = -1;
    n = 0;
    for (i = 0; i < BM_MAX_HANDLES; ++i) {
        unsigned char take = (unsigned char)((want - n + BM_MAX_HANDLES - 1 - i) / (BM_MAX_HANDLES - i));
        if (!take)
            break;
        if ((hs[i] = bm_alloc(take * BM_BANK_BYTES)) < 0)
            break;
        n += take;
    }
    CHECK(n == want, "the whole pool can be allocated");
    CHECK(bm_alloc(1) < 0, "alloc beyond the pool fails");
    for (i = 0; i < BM_MAX_HANDLES; ++i)
        if (hs[i] >= 0)
            bm_free(hs[i]);
    CHECK(bm_stat(&st) == 0 && st.free == want, "all banks back");

    /* a process that exits holding banks gets them reclaimed */
    {
        char *av[] = { "cbank", "child", NULL };
#ifdef __CC65__
        pid = maux_spawn("/bin/cbank", av, NULL, NULL);
#else
        pid = maux_spawn("/bin/lcbank", av, NULL, NULL);
#endif
        CHECK(pid > 0 && waitpid(pid, &status, 0) == pid, "spawn child");
        CHECK(bm_stat(&st) == 0 && st.free == want, "dead child's banks reclaimed");
    }
done:
    printf("%s %u checks\n", bad ? "CBANK FAILED" : "CBANK OK", checks);
    return bad;
}
