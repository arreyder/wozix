/* Regression test for maux kernel PRC_PIPE (src/kernel/process2.s) allocation
 * failure rollback across all reachable failure paths:
 *   A. 1 free allocatable fd (fds 3..6 occupied, fd 7 free):
 *      repeated pipe() -> EINVAL (0xE1), zero OFT/pipe/fd leak, full recovery
 *   B. 0 free allocatable fds (fds 3..7 occupied):
 *      repeated pipe() -> EINVAL (0xE1), zero OFT/pipe leak, full recovery
 *   C. 1 free OFT slot (7 live pipes = 14 OFTs -> PALOBJ_W fails):
 *      repeated pipe() -> EAGAIN (0xE4), zero OFT/pipe/fd leak, full recovery
 *   D. 0 free OFT slots (7 pipes + 1 file = 15 OFTs -> PALOBJ_R fails):
 *      repeated pipe() -> EAGAIN (0xE4), zero OFT/pipe leak, full recovery
 *   E. Invalid user output pointer $C000 (PWRPAR_BYTE fails):
 *      repeated SYS_PIPE -> 0xE1, zero OFT/pipe/fd leak, full recovery
 *
 * Also runs on unmodified stock maux 1.0 (without SYS_KSTAT) as a minimal
 * upstream reproducer: on unpatched maux 1.0, Path A permanently leaks all
 * 8 kernel pipe slots + OFTs so post-release pipe() fails with EAGAIN.
 */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
#include "maux.h"

#define SYS_PIPE 4

static unsigned checks, bad;
static int have_kstat;

#define CHECK(cond, msg) do { \
    ++checks; \
    if (!(cond)) { \
        ++bad; \
        printf("FAIL: %s\n", msg); \
    } \
} while (0)

static void verify_pipe_works(const char *tag)
{
    int pf[2];
    char buf[4];
    int rc = pipe(pf);
    int ok = 0;
    if (rc == 0) {
        if (write(pf[1], "OK", 2) == 2 && read(pf[0], buf, 2) == 2 &&
            buf[0] == 'O' && buf[1] == 'K')
            ok = 1;
        close(pf[0]);
        close(pf[1]);
    }
    if (!ok)
        printf("  diag %s: pipe rc=%d err=%d os=0x%02x\n",
               tag, rc, errno, maux_oserror());
    CHECK(ok, tag);
}

int main(void)
{
    struct maux_kstat_sys ks0, ks1;
    int i;

    have_kstat = (maux_kstat_sys(&ks0) == 0);
    if (have_kstat) {
        printf("INIT banks=%u/%u oft=%u/%u pipe=%u/%u\n",
               ks0.banks_free, ks0.banks_total,
               ks0.oft_used, ks0.oft_max,
               ks0.pipes_used, ks0.pipes_max);
    } else {
        printf("INIT stock-maux (no SYS_KSTAT)\n");
    }

    /* ---- Path A: exactly 1 allocatable fd free (fds 3..6 occupied, fd 7 free) ---- */
    {
        int occ[4], pf[2], nfail = 0, err_ok = 1, kstat_ok = 1, fd7_free = 0;
        for (i = 0; i < 4; ++i)
            occ[i] = dup(0);
        CHECK(occ[0] == 3 && occ[1] == 4 && occ[2] == 5 && occ[3] == 6,
              "A: occupy fds 3..6 leaving only fd 7 free");
        if (have_kstat)
            maux_kstat_sys(&ks0);

        for (i = 0; i < 12; ++i) {
            if (pipe(pf) < 0) {
                ++nfail;
                if (errno != EINVAL || maux_oserror() != 0xE1)
                    err_ok = 0;
                if (have_kstat && maux_kstat_sys(&ks1) == 0) {
                    if (ks1.oft_used != ks0.oft_used || ks1.pipes_used != ks0.pipes_used)
                        kstat_ok = 0;
                }
            } else {
                close(pf[0]);
                close(pf[1]);
            }
        }
        /* Verify fd 7 was not silently stolen by a partial read-end bind */
        {
            int d7 = dup(0);
            if (d7 == 7) {
                fd7_free = 1;
                close(d7);
            } else if (d7 >= 0) {
                close(d7);
            }
        }
        for (i = 0; i < 4; ++i)
            if (occ[i] >= 0)
                close(occ[i]);

        if (have_kstat)
            maux_kstat_sys(&ks1);
        printf("PATH_A fails=%d/12 err=%d fd7=%d oft=%u pipe=%u\n",
               nfail, err_ok, fd7_free,
               have_kstat ? ks1.oft_used : 0u,
               have_kstat ? ks1.pipes_used : 0u);
        CHECK(nfail == 12 && err_ok, "A: 12x pipe() with 1 free fd -> EINVAL/0xE1");
        CHECK(fd7_free, "A: fd 7 not leaked by failed pipe()");
        if (have_kstat)
            CHECK(kstat_ok && ks1.oft_used == 0 && ks1.pipes_used == 0,
                  "A: OFT and pipe counters unchanged + zero after release");
        verify_pipe_works("A: subsequent pipe() succeeds after release");
        if (have_kstat) {
            maux_kstat_sys(&ks1);
            CHECK(ks1.oft_used == 0 && ks1.pipes_used == 0,
                  "A: full reclamation after test pipe close");
        }
    }

    /* ---- Path A2 (upstream boot-lifetime leak reproducer):
     * 9 short-lived children each occupy fds 3..6 (leaving only fd 7 free),
     * call pipe(), and exit. On unpatched maux 1.0, each child permanently
     * leaks 1 write OFT + 1 pipe slot even after exit/reap, exhausting all
     * PIPE_COUNT=8 slots so the parent's subsequent pipe() fails EAGAIN! ---- */
    {
        int nchild_ok = 0;
        for (i = 0; i < 9; ++i) {
            pid_t pid = fork();
            if (pid == 0) {
                int j, occ[4], pf[2], rc;
                for (j = 0; j < 4; ++j)
                    occ[j] = dup(0);
                rc = pipe(pf);
                if (rc == 0) {
                    close(pf[0]);
                    close(pf[1]);
                }
                _exit(rc < 0 ? 0 : 1);
            }
            if (pid > 0) {
                int st = 0;
                waitpid(pid, &st, 0);
                if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
                    ++nchild_ok;
            }
        }
        if (have_kstat)
            maux_kstat_sys(&ks1);
        printf("PATH_A2 children=%d/9 post_oft=%u post_pipe=%u\n",
               nchild_ok,
               have_kstat ? ks1.oft_used : 0u,
               have_kstat ? ks1.pipes_used : 0u);
        CHECK(nchild_ok == 9, "A2: 9x child 1-free-fd pipe() fail cleanly");
        if (have_kstat)
            CHECK(ks1.oft_used == 0 && ks1.pipes_used == 0,
                  "A2: zero boot-lifetime OFT/pipe leak across child exits");
        verify_pipe_works("A2: parent pipe() works after 9 children exit");
    }

    /* ---- Path B: 0 allocatable fds free (fds 3..7 all occupied) ---- */
    {
        int occ[5], pf[2], nfail = 0, err_ok = 1, kstat_ok = 1;
        for (i = 0; i < 5; ++i)
            occ[i] = dup(0);
        CHECK(occ[4] == 7, "B: occupy all fds 3..7");
        if (have_kstat)
            maux_kstat_sys(&ks0);
        for (i = 0; i < 10; ++i) {
            if (pipe(pf) < 0) {
                ++nfail;
                if (errno != EINVAL || maux_oserror() != 0xE1)
                    err_ok = 0;
                if (have_kstat && maux_kstat_sys(&ks1) == 0) {
                    if (ks1.oft_used != ks0.oft_used || ks1.pipes_used != ks0.pipes_used)
                        kstat_ok = 0;
                }
            } else {
                close(pf[0]);
                close(pf[1]);
            }
        }
        for (i = 0; i < 5; ++i)
            if (occ[i] >= 0)
                close(occ[i]);
        CHECK(nfail == 10 && err_ok, "B: 10x pipe() with 0 free fds -> EINVAL/0xE1");
        if (have_kstat) {
            maux_kstat_sys(&ks1);
            CHECK(kstat_ok && ks1.oft_used == 0 && ks1.pipes_used == 0,
                  "B: OFT and pipe counters unchanged + zero");
        }
        verify_pipe_works("B: subsequent pipe() succeeds after release");
    }

    /* ---- Path C & D: 1 free OFT (PALOBJ_W fails) and 0 free OFTs (PALOBJ_R fails) ---- */
    {
        int ctrl[2], pf[2];
        pid_t ch[3];
        int c_fails = 0, c_err = 1, c_ks = 1, c_fd5 = 0;
        int d_fails = 0, d_err = 1, d_ks = 1;

        if (pipe(ctrl) == 0) {
            /* 3 children each hold 2 pipes (6 pipes = 12 OFTs) + ctrl (1 pipe = 2 OFTs)
             * => 7 pipes, 14 OFTs used, leaving EXACTLY 1 free OFT slot (15 max) and
             * 1 free pipe slot, while parent has 3 free fds (5, 6, 7)! */
            for (i = 0; i < 3; ++i) {
                ch[i] = fork();
                if (ch[i] == 0) {
                    int p1[2], p2[2];
                    char c;
                    close(ctrl[1]);
                    (void)pipe(p1);
                    (void)pipe(p2);
                    (void)read(ctrl[0], &c, 1);
                    _exit(0);
                }
            }
            /* Deterministically wait until all 3 children have opened their 6 pipes
             * (total 7 pipes = 14 OFTs), bounded by 60 ticks (1 s). */
            {
                struct maux_tickinfo ta, tb;
                maux_tick(&ta);
                do {
                    if (have_kstat && maux_kstat_sys(&ks0) == 0 &&
                        ks0.pipes_used == 7 && ks0.oft_used == 14)
                        break;
                    maux_tick(&tb);
                } while ((unsigned long)(tb.ticks - ta.ticks) < 60UL);
            }
            if (have_kstat)
                maux_kstat_sys(&ks0);

            /* Path C: 1 free OFT -> PALOBJ_R binds fd 5, then PALOBJ_W fails EAGAIN */
            for (i = 0; i < 10; ++i) {
                if (pipe(pf) < 0) {
                    ++c_fails;
                    if (errno != EAGAIN || maux_oserror() != 0xE4)
                        c_err = 0;
                    if (have_kstat && maux_kstat_sys(&ks1) == 0) {
                        if (ks1.oft_used != ks0.oft_used || ks1.pipes_used != ks0.pipes_used)
                            c_ks = 0;
                    }
                } else {
                    close(pf[0]);
                    close(pf[1]);
                }
            }
            {
                int d5 = dup(0);
                if (d5 == 5) {
                    c_fd5 = 1;
                    close(d5);
                } else if (d5 >= 0) {
                    close(d5);
                }
            }

            /* Path D: open 1 file to consume the 15th (last) OFT -> PALOBJ_R fails EAGAIN */
            {
                int ffd = open("/bin/cat", O_RDONLY);
                if (have_kstat)
                    maux_kstat_sys(&ks0);
                for (i = 0; i < 5; ++i) {
                    if (pipe(pf) < 0) {
                        ++d_fails;
                        if (errno != EAGAIN || maux_oserror() != 0xE4)
                            d_err = 0;
                        if (have_kstat && maux_kstat_sys(&ks1) == 0) {
                            if (ks1.oft_used != ks0.oft_used || ks1.pipes_used != ks0.pipes_used)
                                d_ks = 0;
                        }
                    } else {
                        close(pf[0]);
                        close(pf[1]);
                    }
                }
                if (ffd >= 0)
                    close(ffd);
            }

            close(ctrl[1]);
            for (i = 0; i < 3; ++i)
                if (ch[i] > 0)
                    waitpid(ch[i], 0, 0);
            close(ctrl[0]);

            if (have_kstat)
                maux_kstat_sys(&ks1);
            printf("PATH_CD c=%d/10(e=%d,f5=%d) d=%d/5(e=%d) rec_oft=%u rec_pipe=%u\n",
                   c_fails, c_err, c_fd5, d_fails, d_err,
                   have_kstat ? ks1.oft_used : 0u,
                   have_kstat ? ks1.pipes_used : 0u);
            CHECK(c_fails == 10 && c_err && c_fd5,
                  "C: 10x pipe() with 1 free OFT (PALOBJ_W) -> EAGAIN/0xE4, fd5 free");
            CHECK(d_fails == 5 && d_err,
                  "D: 5x pipe() with 0 free OFTs (PALOBJ_R) -> EAGAIN/0xE4");
            if (have_kstat)
                CHECK(c_ks && d_ks && ks1.oft_used == 0 && ks1.pipes_used == 0,
                      "C+D: zero OFT/pipe leak during failures & full reclaim");
            verify_pipe_works("C+D: subsequent pipe() succeeds after release");
        } else {
            CHECK(0, "C+D: barrier pipe setup");
        }
    }

    /* ---- Path E: invalid user output buffer $C000 (PWRPAR_BYTE fails) ---- */
    {
        void *parm[1];
        int e_fails = 0, e_err = 1, e_ks = 1, e_fd3 = 0;
        parm[0] = (void *)0xC000; /* I/O space: refused by COPYOUT_ENTRY */
        if (have_kstat)
            maux_kstat_sys(&ks0);
        for (i = 0; i < 10; ++i) {
            unsigned r = maux_syscall_a(SYS_PIPE, parm);
            if (r & 0x100) {
                ++e_fails;
                if ((r & 0xFF) != 0xE1)
                    e_err = 0;
                if (have_kstat && maux_kstat_sys(&ks1) == 0) {
                    if (ks1.oft_used != ks0.oft_used || ks1.pipes_used != ks0.pipes_used)
                        e_ks = 0;
                }
            }
        }
        {
            int d3 = dup(0);
            if (d3 == 3) {
                e_fd3 = 1;
                close(d3);
            } else if (d3 >= 0) {
                close(d3);
            }
        }
        if (have_kstat)
            maux_kstat_sys(&ks1);
        printf("PATH_E fails=%d/10 err=%d fd3=%d oft=%u pipe=%u\n",
               e_fails, e_err, e_fd3,
               have_kstat ? ks1.oft_used : 0u,
               have_kstat ? ks1.pipes_used : 0u);
        CHECK(e_fails == 10 && e_err && e_fd3,
              "E: 10x SYS_PIPE($C000) -> 0xE1, fd3 free");
        if (have_kstat)
            CHECK(e_ks && ks1.oft_used == 0 && ks1.pipes_used == 0,
                  "E: zero OFT/pipe leak on PWRPAR_BYTE failure");
        verify_pipe_works("E: subsequent pipe() succeeds after bad ptr");
    }

    printf("%s %u checks\n", bad ? "CPIPELEAK FAILED" : "CPIPELEAK OK", checks);
    return bad ? 1 : 0;
}
