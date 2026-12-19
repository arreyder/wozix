/* Minimal regression test for SDK integer-truncation / narrowing defects
 * (T1..T8). Compiles cleanly with both LLVM-MOS (mos-maux-clang) and cc65
 * (maux-cl65).
 *
 * Tests:
 *   T1: ftruncate(256 + fd, 0) / ftruncate(-256 + fd, 0) must fail EBADF
 *       and must NOT truncate open fd.
 *   T2: dup2(256 + fd, 4) / dup2(fd, 256 + 4) / dup2(-256 + fd, 4) must
 *       fail EBADF and must NOT open fd 4.
 *   T3: tcgetattr(256, &t) / tcgetattr(-256, &t) / tcsetattr(256, ...) must
 *       fail EBADF and must NOT alias fd 0 (stdin).
 *   T4: maux_ttygeo(256, &g) / ioctl(256, TIOCGWINSZ, &ws) must fail EBADF
 *       and must NOT alias fd 0 (stdin).
 *   T5: kill(256 + pid, 0) / kill(-256 + pid, 0) must fail ESRCH;
 *       kill(pid, 256) / kill(pid, -1) / kill(pid, 256 + SIGUSR1) must fail
 *       EINVAL and must NOT deliver a signal to self.
 *   T6: maux_pstat(65, &pst) / maux_kstat_proc(65, &kp) must fail EINVAL
 *       and must NOT alias slot 1 (init) via slot & 0x3F.
 *   T7: bm_alloc(0xFFFFFFFFUL) / bm_alloc(0xFFFF4201UL) must fail ENOMEM
 *       and must NOT wrap 32-bit size to 1 bank.
 *   T8: read(256, buf, 0) / write(256, buf, 0) / read(-1, buf, 0) /
 *       write(-1, buf, 0) must fail EBADF (not return 0).
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#include "bankmem.h"
#include "kstat.h"
#include "maux.h"

static unsigned checks, fails;

static void chk(int ok, const char *tag)
{
    ++checks;
    if (!ok) {
        ++fails;
        printf("FAIL:%s ", tag);
    }
}

int main(void)
{
    int fd, fd4, r;
    pid_t me = getpid();
    struct stat st;
    struct termios ti;
    struct maux_ttygeo geo;
    struct winsize ws;
    struct maux_pstat pst;
    struct maux_kstat_proc kp;
    bm_handle h;
    unsigned char pool_free0 = 0;
    char buf[4];

    /* Setup file for T1 / T2 */
    unlink("/tmp/t1.dat");
    fd = open("/tmp/t1.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
    chk(fd >= 3 && fd <= 7, "setup-open");
    if (fd >= 0) {
        chk(write(fd, "ABCDEFGH", 8) == 8, "setup-write");

        /* T1: ftruncate fd narrowing */
        errno = 0;
        r = ftruncate(256 + fd, 0);
        chk(r == -1 && errno == EBADF, "T1-ftrunc-hi");
        errno = 0;
        r = ftruncate(-256 + fd, 0);
        chk(r == -1 && errno == EBADF, "T1-ftrunc-neg");
        chk(fstat(fd, &st) == 0 && st.st_size == 8, "T1-size-intact");

        /* T2: dup2 / maux_dup2 fd narrowing */
        fd4 = (fd == 3) ? 4 : 3;
        close(fd4);
        errno = 0;
        r = dup2(256 + fd, fd4);
        chk(r == -1 && errno == EBADF, "T2-dup2-oldhi");
        errno = 0;
        r = dup2(fd, 256 + fd4);
        chk(r == -1 && errno == EBADF, "T2-dup2-newhi");
        errno = 0;
        r = dup2(-256 + fd, fd4);
        chk(r == -1 && errno == EBADF, "T2-dup2-oldneg");
        /* Verify fd4 was NOT opened by the rejected dup2 calls */
        r = fstat(fd4, &st);
        chk(r == -1, "T2-fd4-unopened");
        if (r == 0)
            close(fd4);

        close(fd);
    }
    unlink("/tmp/t1.dat");

    /* T3: tcgetattr / tcsetattr fd narrowing */
    memset(&ti, 0, sizeof ti);
    errno = 0;
    r = tcgetattr(256, &ti);
    chk(r == -1 && errno == EBADF, "T3-tcget-256");
    errno = 0;
    r = tcgetattr(-256, &ti);
    chk(r == -1 && errno == EBADF, "T3-tcget-neg");
    if (tcgetattr(0, &ti) == 0) {
        errno = 0;
        r = tcsetattr(256, TCSANOW, &ti);
        chk(r == -1 && errno == EBADF, "T3-tcset-256");
    }

    /* T4: maux_ttygeo / ioctl(TIOCGWINSZ) fd narrowing */
    errno = 0;
    r = maux_ttygeo(256, &geo);
    chk(r == -1 && errno == EBADF, "T4-ttygeo-256");
    errno = 0;
    r = ioctl(256, TIOCGWINSZ, &ws);
    chk(r == -1 && errno == EBADF, "T4-ioctl-256");

    /* T6: maux_pstat / maux_kstat_proc slot & 0x3F masking */
    errno = 0;
    r = maux_pstat(65, &pst);
    chk(r == -1 && errno == EINVAL, "T6-pstat-65");
    errno = 0;
    r = maux_kstat_proc(65, &kp);
    chk(r == -1 && errno == EINVAL, "T6-kstat-65");

    /* T7: bm_alloc 32-bit unsigned wrap (needs 4+ MiB RAMWorks pool).
     * The rejection must leave the pool untouched: free banks before and
     * after must match (integration addition). */
    {
        struct maux_kstat_sys k0;
        chk(maux_kstat_sys(&k0) == 0, "T7-kstat-before");
        pool_free0 = k0.pool_free;
    }
    errno = 0;
    h = bm_alloc(0xFFFFFFFFUL);
    chk(h == -1 && errno == ENOMEM, "T7-bmalloc-max");
    if (h >= 0)
        bm_free(h);
    errno = 0;
    h = bm_alloc(0xFFFF4201UL);
    chk(h == -1 && errno == ENOMEM, "T7-bmalloc-wrap");
    if (h >= 0)
        bm_free(h);
    {
        struct maux_kstat_sys k1;
        chk(maux_kstat_sys(&k1) == 0 && k1.pool_free == pool_free0, "T7-pool-unchanged");
    }

    /* T8: read / write with count=0 on invalid fd */
    errno = 0;
    r = read(256, buf, 0);
    chk(r == -1 && errno == EBADF, "T8-read0-256");
    errno = 0;
    r = write(256, buf, 0);
    chk(r == -1 && errno == EBADF, "T8-write0-256");
    errno = 0;
    r = read(-1, buf, 0);
    chk(r == -1 && errno == EBADF, "T8-read0-neg");
    errno = 0;
    r = write(-1, buf, 0);
    chk(r == -1 && errno == EBADF, "T8-write0-neg");

    /* T5: kill() pid & sig narrowing (last: unpatched kill(me,-1) may terminate) */
    errno = 0;
    r = kill((pid_t)(256 + me), 0);
    chk(r == -1 && errno == ESRCH, "T5-kill-pidhi");
    errno = 0;
    r = kill((pid_t)(-256 + me), 0);
    chk(r == -1 && errno == ESRCH, "T5-kill-pidneg");
    errno = 0;
    r = kill(me, 256);
    chk(r == -1 && errno == EINVAL, "T5-kill-sig256");
    signal(SIGUSR1, SIG_IGN);
    errno = 0;
    r = kill(me, 256 + SIGUSR1);
    chk(r == -1 && errno == EINVAL, "T5-kill-sighi");
    errno = 0;
    r = kill(me, -1);
    chk(r == -1 && errno == EINVAL, "T5-kill-signeg");

    printf("\n%s %u/%u\n", fails ? "CTRUNC FAILED" : "CTRUNC OK",
           checks - fails, checks);
    return fails ? 1 : 0;
}
