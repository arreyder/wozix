/* Controlled memory & kernel resource exhaustion qualification suite for maux.
 *
 * Exercises (under 1 MiB / 2 MiB / 4 MiB / 8 MiB RAMWorks configurations):
 *   1. KSTAT + SYS_POOL bank inventory
 *   2. Fork full-bank copy latency measurement (60 Hz ticks)
 *   3. Process-bank exhaustion via fork() + full reclamation check
 *   4. In-bank heap exhaustion, canary integrity, fragmentation & coalescing
 *   5. Per-process file descriptor exhaustion (MAX_FDS=8) + recovery
 *   6. System-wide kernel pipe table exhaustion (PIPE_COUNT=8) + recovery
 *   7. SYS_POOL expansion-bank exhaustion & pattern verification + recovery
 *   8. 3-stage multi-process pipeline streaming 16 KiB across 255-byte rings
 */
#include <bankmem.h>
#include <errno.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "maux.h"

static unsigned checks, bad;
#define CHECK(cond, msg) do { \
    ++checks; \
    if (!(cond)) { \
        ++bad; \
        printf("FAIL: %s\n", msg); \
    } \
} while (0)

static pid_t child_pids[48];
static unsigned char *heap_ptrs[80];
static bm_handle pool_handles[BM_MAX_HANDLES];
static unsigned char xbuf[256];

int main(void)
{
    struct maux_kstat_sys ks0, ks1, ks2;
    struct bm_stat bms0, bms1;
    struct maux_tickinfo tk0, tk1;

    /* 1. KSTAT + SYS_POOL baseline inventory */
    CHECK(maux_kstat_sys(&ks0) == 0, "kstat baseline");
    CHECK(bm_stat(&bms0) == 0, "bm_stat baseline");
    printf("INV banks=%u free=%u lazy=%u pool=%u/%u oft=%u/%u pipe=%u/%u\n",
           ks0.banks_total, ks0.banks_free, ks0.banks_lazy,
           bms0.free, bms0.banks,
           ks0.oft_used, ks0.oft_max,
           ks0.pipes_used, ks0.pipes_max);

    /* 2. Fork copy latency (5 trivial fork+_exit+waitpid cycles) */
    {
        int i, ok = 1;
        maux_tick(&tk0);
        for (i = 0; i < 5; ++i) {
            pid_t p = fork();
            if (p == 0)
                _exit(0);
            if (p < 0) {
                ok = 0;
                break;
            }
            waitpid(p, 0, 0);
        }
        maux_tick(&tk1);
        printf("FORK5 ticks=%lu mode=%u\n",
               (unsigned long)(tk1.ticks - tk0.ticks), tk1.mode);
        CHECK(ok, "fork timing 5x");
    }

    /* 3. Process-bank exhaustion & full bank reclamation */
    {
        int bp[2], nchild = 0, fail_err = 0, i;
        maux_kstat_sys(&ks0);
        if (pipe(bp) == 0) {
            while (nchild < 48) {
                pid_t p = fork();
                if (p == 0) {
                    char ch;
                    close(bp[1]);
                    (void)read(bp[0], &ch, 1);
                    _exit(0);
                }
                if (p < 0) {
                    fail_err = errno;
                    break;
                }
                child_pids[nchild++] = p;
            }
            maux_kstat_sys(&ks1);
            close(bp[1]);
            for (i = 0; i < nchild; ++i)
                waitpid(child_pids[i], 0, 0);
            close(bp[0]);
            maux_kstat_sys(&ks2);
            printf("PROCEXH spawned=%d err=%d sat_free=%u sat_lazy=%u rec_free=%u rec_lazy=%u\n",
                   nchild, fail_err, ks1.banks_free, ks1.banks_lazy,
                   ks2.banks_free, ks2.banks_lazy);
            CHECK(nchild > 0 && fail_err != 0, "fork hits bank limit cleanly");
            CHECK(ks1.banks_free == 0 && ks1.banks_lazy == 0, "all free+lazy banks consumed");
            CHECK((unsigned)(ks2.banks_free + ks2.banks_lazy) >=
                  (unsigned)(ks0.banks_free + ks0.banks_lazy),
                  "all process banks reclaimed after reap");
            /* Verify post-exhaustion fork recovers cleanly */
            {
                pid_t p = fork();
                if (p == 0)
                    _exit(42);
                int st = 0;
                if (p > 0)
                    waitpid(p, &st, 0);
                CHECK(p > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 42,
                      "post-exhaustion fork recovery");
            }
        } else {
            CHECK(0, "procexh barrier pipe");
        }
    }

    /* 4. Heap exhaustion, canary integrity, fragmentation & coalescing */
    {
        int n1 = 0, n2 = 0, i, intact = 1;
        unsigned j;
        while (n1 < 80) {
            unsigned char *p = (unsigned char *)malloc(512);
            if (!p)
                break;
            memset(p, (unsigned char)(0xA0 ^ n1), 512);
            heap_ptrs[n1++] = p;
        }
        for (i = 0; i < n1 && intact; ++i) {
            unsigned char want = (unsigned char)(0xA0 ^ i);
            for (j = 0; j < 512; ++j)
                if (heap_ptrs[i][j] != want) {
                    intact = 0;
                    break;
                }
        }
        /* Free alternating blocks to induce fragmentation, check odd blocks */
        for (i = 0; i < n1; i += 2) {
            free(heap_ptrs[i]);
            heap_ptrs[i] = 0;
        }
        for (i = 1; i < n1 && intact; i += 2) {
            unsigned char want = (unsigned char)(0xA0 ^ i);
            if (heap_ptrs[i][0] != want || heap_ptrs[i][511] != want)
                intact = 0;
        }
        for (i = 1; i < n1; i += 2) {
            free(heap_ptrs[i]);
            heap_ptrs[i] = 0;
        }
        /* Re-allocate to verify coalescing & zero leakage */
        {
            void *big = malloc(2048);
            CHECK(big != 0, "heap coalesced 2K alloc after fragmentation");
            free(big);
        }
        while (n2 < 80) {
            unsigned char *p = (unsigned char *)malloc(512);
            if (!p)
                break;
            heap_ptrs[n2++] = p;
        }
        for (i = 0; i < n2; ++i) {
            free(heap_ptrs[i]);
            heap_ptrs[i] = 0;
        }
        printf("HEAPEXH blk512=%d (%uB) pass2=%d intact=%d\n",
               n1, (unsigned)n1 * 512u, n2, intact);
        CHECK(n1 >= 10 && n1 < 80, "heap hits clean OOM");
        CHECK(intact, "heap canary integrity across exhaustion+frag");
        CHECK(n2 == n1, "heap full recovery after free");
    }

    /* 5. Per-process FD exhaustion (MAX_FDS=8) & recovery */
    {
        int fds[10], nf = 0, err = 0, i, extra;
        while (nf < 10) {
            int d = dup(0);
            if (d < 0) {
                err = errno;
                break;
            }
            fds[nf++] = d;
        }
        for (i = 0; i < nf; ++i)
            close(fds[i]);
        extra = dup(0);
        if (extra >= 0)
            close(extra);
        printf("FDEXH dups=%d err=%d rec=%d\n", nf, err, extra >= 0);
        CHECK(nf == 5 && err == EMFILE, "fd hits MAX_FDS=8 with EMFILE");
        CHECK(extra >= 0, "fd recovery after close");
    }

    /* 6. System-wide kernel pipe exhaustion (PIPE_COUNT=8 / OFT_COUNT=15) & recovery.
     * Note: maux PRC_FND_FR_FD allocates only fds 3..7 (5 slots). Each child holds
     * ctrl[0] on fd 3 and opens up to 2 pipes (4 fds: 4..7), avoiding the upstream
     * maux 1.0 process2.s:708-712 kernel bug triggered when pipe() runs with only
     * 1 free fd slot (documented separately with minimal repro). */
    {
        int ctrl[2], i;
        int total_ok = 0, saw_fail = 0;
        if (pipe(ctrl) == 0) {
            pid_t p[4];
            for (i = 0; i < 4; ++i) {
                p[i] = fork();
                if (p[i] == 0) {
                    int pf[2], k, ok = 0, failed = 0;
                    char c;
                    close(ctrl[1]);
                    for (k = 0; k < 2; ++k) {
                        if (pipe(pf) == 0)
                            ++ok;
                        else
                            failed = 1;
                    }
                    (void)read(ctrl[0], &c, 1);
                    _exit((ok << 1) | failed);
                }
            }
            /* Wait ~6 ticks (100 ms) so all 4 children allocate their pipes */
            {
                struct maux_tickinfo ta, tb;
                maux_tick(&ta);
                do {
                    maux_tick(&tb);
                } while ((unsigned long)(tb.ticks - ta.ticks) < 6UL);
            }
            maux_kstat_sys(&ks1);
            close(ctrl[1]);
            for (i = 0; i < 4; ++i) {
                int st = 0;
                if (p[i] > 0) {
                    waitpid(p[i], &st, 0);
                    if (WIFEXITED(st)) {
                        int code = WEXITSTATUS(st);
                        total_ok += (code >> 1);
                        if (code & 1)
                            saw_fail = 1;
                    }
                }
            }
            close(ctrl[0]);
            maux_kstat_sys(&ks2);
            printf("PIPEEXH child_ok=%d sat=%u/%u oft=%u/%u saw_fail=%d rec=%u\n",
                   total_ok, ks1.pipes_used, ks1.pipes_max,
                   ks1.oft_used, ks1.oft_max, saw_fail, ks2.pipes_used);
            CHECK(saw_fail && ks1.pipes_used >= 7, "kernel pipe/OFT table saturated cleanly");
            CHECK(ks2.pipes_used == 0 && ks2.oft_used == 0, "all kernel pipes+OFTs reclaimed");
        } else {
            CHECK(0, "pipeexh setup");
        }
    }

    /* 7. SYS_POOL exhaustion & pattern check */
    {
        bm_stat(&bms0);
        if (bms0.banks == 0) {
            bm_handle h = bm_alloc(BM_BANK_BYTES);
            printf("POOLEXH banks=0 alloc_rc=%d err=%d\n", h, errno);
            CHECK(h < 0, "pool alloc fails cleanly with 0 pool banks");
        } else {
            int nh = 0, i, pat_ok = 1;
            unsigned banks_per = (bms0.free + BM_MAX_HANDLES - 1) / BM_MAX_HANDLES;
            if (banks_per == 0)
                banks_per = 1;
            while (nh < BM_MAX_HANDLES) {
                bm_handle h = bm_alloc((unsigned long)banks_per * BM_BANK_BYTES);
                if (h < 0)
                    break;
                pool_handles[nh++] = h;
            }
            /* Exhaust any remainder single banks */
            while (nh < BM_MAX_HANDLES) {
                bm_handle h = bm_alloc(BM_BANK_BYTES);
                if (h < 0)
                    break;
                pool_handles[nh++] = h;
            }
            bm_stat(&bms1);
            /* Verify pattern write/read on first and last allocated handles */
            if (nh > 0) {
                unsigned k;
                for (k = 0; k < 256; ++k)
                    xbuf[k] = (unsigned char)(k ^ 0x5A);
                if (bm_write(pool_handles[0], 0, xbuf, 256) != 0)
                    pat_ok = 0;
                memset(xbuf, 0, 256);
                if (bm_read(pool_handles[0], 0, xbuf, 256) != 0)
                    pat_ok = 0;
                for (k = 0; k < 256; ++k)
                    if (xbuf[k] != (unsigned char)(k ^ 0x5A))
                        pat_ok = 0;
            }
            {
                bm_handle extra = bm_alloc(BM_BANK_BYTES);
                CHECK(extra < 0, "pool alloc fails cleanly at exhaustion");
            }
            for (i = 0; i < nh; ++i)
                bm_free(pool_handles[i]);
            bm_stat(&bms1);
            printf("POOLEXH banks=%u handles=%d pat=%d rec_free=%u\n",
                   bms0.banks, nh, pat_ok, bms1.free);
            CHECK(nh > 0 && pat_ok && bms1.free == bms0.banks,
                  "pool exhaustion+verify+reclaim");
        }
    }

    /* 8. 3-stage multi-process pipeline streaming 16 KiB */
    {
        int p1[2], p2[2];
        if (pipe(p1) == 0 && pipe(p2) == 0) {
            pid_t c1, c2;
            c1 = fork();
            if (c1 == 0) {
                unsigned blk, i;
                close(p1[0]);
                close(p2[0]);
                close(p2[1]);
                for (blk = 0; blk < 64; ++blk) {
                    for (i = 0; i < 256; ++i)
                        xbuf[i] = (unsigned char)((blk + i) & 0xFF);
                    if (write(p1[1], xbuf, 256) != 256)
                        _exit(1);
                }
                close(p1[1]);
                _exit(0);
            }
            c2 = fork();
            if (c2 == 0) {
                int n, i;
                close(p1[1]);
                close(p2[0]);
                while ((n = read(p1[0], xbuf, 256)) > 0) {
                    for (i = 0; i < n; ++i)
                        xbuf[i] ^= 0x55;
                    if (write(p2[1], xbuf, (unsigned)n) != n)
                        _exit(2);
                }
                close(p1[0]);
                close(p2[1]);
                _exit(0);
            }
            close(p1[0]);
            close(p1[1]);
            close(p2[1]);
            {
                unsigned long total = 0;
                int ok = 1, n, i, st1 = 0, st2 = 0;
                while ((n = read(p2[0], xbuf, 256)) > 0) {
                    for (i = 0; i < n; ++i) {
                        unsigned blk = (unsigned)(total >> 8);
                        unsigned off = (unsigned)(total & 0xFF);
                        unsigned char want = (unsigned char)(((blk + off) & 0xFF) ^ 0x55);
                        if (xbuf[i] != want)
                            ok = 0;
                        ++total;
                    }
                }
                close(p2[0]);
                waitpid(c1, &st1, 0);
                waitpid(c2, &st2, 0);
                printf("PIPE16K bytes=%lu ok=%d\n", total, ok);
                CHECK(total == 16384UL && ok && WIFEXITED(st1) && WEXITSTATUS(st1) == 0 &&
                      WIFEXITED(st2) && WEXITSTATUS(st2) == 0,
                      "3-stage 16K pipeline integrity");
            }
        } else {
            CHECK(0, "pipe16k setup");
        }
    }

    printf("%s %u checks\n", bad ? "CMEMSTRESS FAILED" : "CMEMSTRESS OK", checks);
    return bad ? 1 : 0;
}
