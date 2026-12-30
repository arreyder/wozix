/* Time for maux programs: ProDOS's clock (SYS_CLOCK) for the date, maux's
 * 60 Hz tick (SYS_TICK, SYS_SLPUNTIL) for clock(), sleep() and usleep().
 * ProDOS keeps local time with no zone and minute resolution; maux reads
 * the global page as ProDOS left it (it refreshes on file calls only). */
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include "internal.h"

static unsigned char tick[5];

/* ProDOS date: yyyyyyym mmmddddd; time: hour in the high byte, minute low.
 * Years 0-39 are 2000-2039 and 40-99 are 1940-1999 (ProDOS 2.4 rule). */
unsigned long maux_prodos_time(unsigned date, unsigned time)
{
    static const unsigned mdays[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    unsigned y, m, d, days;
    if (!date)
        return 0;
    y = date >> 9;
    m = (date >> 5) & 0x0F;
    d = date & 0x1F;
    y += y < 40 ? 2000 : 1900;
    if (m < 1 || m > 12 || d < 1)
        return 0;
    days = (y - 1970) * 365 + (y - 1969) / 4 + mdays[m - 1] + d - 1;
    if (m > 2 && (y & 3) == 0)
        ++days;                     /* 2000 is a leap year; 1900 is not in range */
    return ((unsigned long)days * 24 + ((time >> 8) & 0x1F)) * 3600UL + (time & 0x3F) * 60UL;
}

/* Tick count; mode 0 or 3 in byte 0 means no tick source (it never moves). */
static int ticks(unsigned long *now)
{
    void *parm[1];
    unsigned char e;
    parm[0] = tick;
    if ((e = maux_syscall(SYS_TICK, parm)) != 0)
        return maux_fail(e);
    *now = tick[1] | ((unsigned)tick[2] << 8) | ((unsigned long)tick[3] << 16)
           | ((unsigned long)tick[4] << 24);
    if (tick[0] == 0 || tick[0] == 3) {
        errno = ENOSYS;
        return -1;
    }
    return 0;
}

int clock_gettime(clockid_t id, struct timespec *tp)
{
    unsigned char c[4];
    void *parm[1];
    unsigned long t;
    unsigned char e;
#ifdef CLOCK_MONOTONIC
    if (id == CLOCK_MONOTONIC) {
        if (ticks(&t) < 0)
            return -1;
        tp->tv_sec = (time_t)(t / 60UL);
        tp->tv_nsec = (long)((t % 60UL) * 16666667UL);
        return 0;
    }
#else
    (void)id;
#endif
    parm[0] = c;
    if ((e = maux_syscall(SYS_CLOCK, parm)) != 0)
        return maux_fail(e);
    if ((t = maux_prodos_time(c[0] | (c[1] << 8), c[2] | (c[3] << 8))) == 0) {
        errno = ENOSYS;             /* no clock card / driver */
        return -1;
    }
    tp->tv_sec = t;
    tp->tv_nsec = 0;
    return 0;
}

#ifndef __CC65__
/* cc65's time() is built on clock_gettime; LLVM-MOS's common libc has none. */
time_t time(time_t *t)
{
    struct timespec ts;
    time_t r = clock_gettime(CLOCK_REALTIME, &ts) < 0 ? (time_t)-1 : ts.tv_sec;
    if (t)
        *t = r;
    return r;
}
#else
unsigned long __clocks_per_sec(void)
{
    return 60;
}
#endif

clock_t clock(void)
{
    unsigned long now;
    return ticks(&now) < 0 ? (clock_t)-1 : (clock_t)now;
}

static int sleep_ticks(unsigned long n)
{
    unsigned long target;
    unsigned char e;
    if (ticks(&target) < 0)
        return -1;
    target += n;
    while ((e = maux_syscall(SYS_SLPUNTIL, &target)) != 0)
        return maux_fail(e);        /* runs maux_intr_hook on MAUX_ERR_INTR */
    return 0;
}

unsigned sleep(unsigned seconds)
{
    unsigned long start, now;
    if (ticks(&start) < 0)
        return seconds;
    if (sleep_ticks(seconds * 60UL) == 0)
        return 0;
    ticks(&now);
    now = (now - start) / 60;
    return now >= seconds ? 0 : seconds - (unsigned)now;
}

int usleep(unsigned long usec)
{
    return sleep_ticks((usec + 16666UL) / 16667UL);
}
