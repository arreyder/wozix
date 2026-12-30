/* w -- uptime, and who is doing what (A2-876).
 *
 *   14:05 up 2:11, 1 user, idle 93%
 *   USER     TTY    LOGIN CPU   WHAT
 *
 * WHAT is the deepest command under the session's shell; CPU the seconds
 * that shell and its children have used. There is no load average or tty
 * idle time: the kernel keeps neither. */
#include <time.h>

#include <tinyfmt.h>

#include "tz.h"
#include "utmp.h"
#include "who_proc.h"

/* A2-1637: shift an epoch into local wall time; 0 stays "no time" (dashes). */
static unsigned long wc_local(const struct maux_tz *tz, unsigned long t)
{
    return t ? t + (unsigned long)maux_tz_offset(tz, (long)t) : 0;
}

static void column(const char *s, unsigned width)
{
    unsigned n = 0;

    while (s[n])
        n++;
    tf_write(1, s, n);
    do
        tf_putc(1, ' ');
    while (++n < width);
}

int main(void)
{
    static struct utmp_ent u[UT_MAX];
    static struct wc_proc p[WC_MAX];
    struct maux_kstat_sys sys;
    struct maux_tickinfo tick;
    struct maux_tz tz;
    int n = ut_read_any(u, UT_MAX), np = wc_load(p), i, users = 0;
    char text[64];
    time_t now = time(0);               /* after the file reads: the ProDOS */
                                        /* clock refreshes on file calls */

    maux_tz_load(&tz, 0, 0);            /* A2-1637: local time, not RTC UTC */
    for (i = 0; i < n; i++)
        if (wc_alive(p, np, u[i].pid))
            users++;

    if (now != (time_t)-1 && now != 0)
        now = (time_t)((long)now + maux_tz_offset(&tz, (long)now));
    wc_clock(now == (time_t)-1 ? 0 : (unsigned long)now, text);
    tf_puts(1, text);
    if (!maux_tick(&tick)) {
        wc_span(tick.ticks / 60, text);
        tf_puts(1, " up ");
        tf_puts(1, text);
    }
    tf_puts(1, ", ");
    tf_u32(1, (unsigned long)users);
    tf_puts(1, users == 1 ? " user" : " users");
    if (!maux_kstat_sys(&sys) && sys.ticks >= 100) {
        tf_puts(1, ", idle ");
        tf_u32(1, sys.idle_ticks / (sys.ticks / 100));
        tf_putc(1, '%');
    }
    tf_nl(1);
    if (!users)
        return 0;

    tf_puts(1, "USER     TTY    LOGIN CPU    WHAT\n");
    for (i = 0; i < n; i++) {
        unsigned long cpu;
        int at;
        char when[6];

        if (!wc_alive(p, np, u[i].pid))
            continue;
        at = wc_session(p, np, u[i].pid, &cpu);
        column(u[i].user, 9);
        column(u[i].line, 7);
        wc_clock(wc_local(&tz, u[i].login), when);
        column(when, 6);
        wc_num(text, cpu / 60);
        column(text, 7);
        if (at >= 0 && !maux_pstat_cmd(p[at].slot, text, sizeof text))
            tf_puts(1, text);
        else
            tf_putc(1, '-');
        tf_nl(1);
    }
    return 0;
}
