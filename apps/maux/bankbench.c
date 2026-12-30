/* bankbench: N11 RamWorks bank-switch / SYS_POOL copy-cost microbenchmark.
 *
 * Measures the round-trip cost of a pool write + read for 64/256/1024/4096 B
 * payloads via sdk/maux/include/bankmem.h (kernel SYS_POOL, local maux patch
 * 0004), verifying byte-exact data integrity on every readback and emitting a
 * machine-parseable table for MAME profiling:
 *
 *   BANKBENCH size=<B> iters=<N> ticks=<clock()> syscalls=<SYS_POOL calls> status=OK
 *
 * Runs only on a patched kernel (SYS_POOL); a kernel without the pool prints
 * status=NOPOOL and exits 0. HOST-only build here; the live profile is Agent 2's
 * MAME run.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "../../sdk/maux/include/bankmem.h"

static unsigned char src[4096], dst[4096];

static void fill(unsigned char *p, unsigned n, unsigned char seed)
{
    unsigned i;
    for (i = 0; i < n; ++i)
        p[i] = (unsigned char)(i * 7 + seed + (i >> 8));
}

static int one(unsigned size, unsigned iters)
{
    bm_handle h;
    unsigned long t0, t1, sc0, sc1;
    unsigned i;

    h = bm_alloc(size);
    if (h < 0)
        return -1;
    fill(src, size, (unsigned char)(size & 0xff));
    sc0 = bm_syscalls();
    t0 = (unsigned long)clock();
    for (i = 0; i < iters; ++i) {
        if (bm_write(h, 0, src, size) < 0 || bm_read(h, 0, dst, size) < 0)
            return -1;
        if (memcmp(src, dst, size) != 0) { /* integrity */
            errno = EIO;
            return -1;
        }
    }
    t1 = (unsigned long)clock();
    sc1 = bm_syscalls();
    printf("BANKBENCH size=%u iters=%u ticks=%lu syscalls=%lu status=OK\n",
           size, iters, t1 - t0, sc1 - sc0);
    bm_free(h);
    return 0;
}

int main(void)
{
    static const unsigned sizes[] = { 64, 256, 1024, 4096 };
    struct bm_stat st;
    unsigned k;

    if (bm_stat(&st) < 0 || st.banks == 0) {
        printf("BANKBENCH size=0 iters=0 ticks=0 syscalls=0 status=NOPOOL\n");
        return 0;
    }
    printf("pool banks=%u free=%u pages_per_bank=%u\n",
           st.banks, st.free, st.pages_per_bank);
    for (k = 0; k < sizeof sizes / sizeof sizes[0]; ++k) {
        unsigned size = sizes[k];
        unsigned iters = size <= 256 ? 64u : (size <= 1024 ? 16u : 8u);
        if (one(size, iters) < 0) {
            printf("BANKBENCH size=%u iters=%u ticks=0 syscalls=0 status=FAIL errno=%d\n",
                   size, iters, errno);
            return 1;
        }
    }
    printf("BANKBENCH DONE\n");
    return 0;
}
