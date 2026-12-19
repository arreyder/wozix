/* who -- the sessions getty recorded (A2-876). Prints nothing when there is
 * no utmp, and leaves out records whose shell has gone. */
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
    struct maux_tz tz;
    int n = ut_read_any(u, UT_MAX), np, i, head = 0;

    if (n <= 0)
        return 0;
    maux_tz_load(&tz, 0, 0);            /* A2-1637: local login times */
    np = wc_load(p);
    for (i = 0; i < n; i++) {
        char pid[11], when[6];

        if (!wc_alive(p, np, u[i].pid))
            continue;
        if (!head++)
            tf_puts(1, "USER     TTY    PID LOGIN\n");
        wc_num(pid, u[i].pid);
        wc_clock(wc_local(&tz, u[i].login), when);
        column(u[i].user, 9);
        column(u[i].line, 7);
        column(pid, 4);
        tf_puts(1, when);
        tf_nl(1);
    }
    return 0;
}
