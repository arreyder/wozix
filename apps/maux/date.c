/* date -- print the date and time in the system timezone (A2-1637).
 *
 *   date            local time:  YYYY-MM-DD HH:MM ABBR
 *   date -u         UTC:         YYYY-MM-DD HH:MM UTC
 *   date +FORMAT    custom, strftime subset (see date_core.h)
 *   date -h         help (exit 0)
 *
 * The kernel RTC is UTC; the zone comes from $TZ, /etc/timezone, then UTC
 * (sdk/maux/include/tz.h).  `tzset` shows and sets /etc/timezone.  With no
 * clock card the ProDOS global page reads zero: `date` refuses to print a
 * garbage stamp, exactly like the native tool (message on stderr, exit 1).
 * Seconds are always :00 on this machine -- the clock keeps minutes -- but
 * they print so +FORMAT and `date -u` match what a script expects.
 */
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <tinyfmt.h>

#include "tz.h"
#include "date_core.h"

static void help(void)
{
    tf_puts(1,
            "usage: date [-u] [+FORMAT]\n"
            "       date -h | --help\n"
            "  -u       UTC instead of the local zone\n"
            "  +FORMAT  %Y %m %d %H %M %S %y %Z %z %s %a %b %j\n"
            "           %D %T %R %F %n %t %%\n");
}

int main(int argc, char *argv[])
{
    struct maux_tz tz;
    struct date_fields f;
    const char *fmt = 0;
    const char *abbr;
    time_t now;
    int utc = 0, i;
    unsigned k;

    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "-u") == 0)
            utc = 1;
        else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            help();
            return 0;
        } else if (a[0] == '+') {
            fmt = a + 1;
        } else {
            tf_puts(2, "usage: date [-u] [+FORMAT]\n");
            return 2;
        }
    }
    if (utc)
        maux_tz_utc(&tz);
    else
        maux_tz_load(&tz, 0, 0);

    now = time(0);
    if (now == (time_t)-1 || now == 0) {
        tf_puts(2, "date: no clock\n");
        return 1;
    }
    maux_tz_localtime(&tz, (long)now, &f.year, &f.mon, &f.day, &f.hour, &f.min,
                      &f.sec, &f.wday, &f.yday);
    f.epoch = (long)now;
    f.off = maux_tz_offset(&tz, (long)now);
    abbr = maux_tz_abbr(&tz, (long)now);
    for (k = 0; abbr[k] && k + 1 < sizeof f.abbr; k++)
        f.abbr[k] = abbr[k];
    f.abbr[k] = '\0';

    if (fmt) {
        char buf[160];
        int n = date_fmt(buf, sizeof buf, fmt, &f);
        if (n < 0) {
            tf_puts(2, "date: bad format\n");
            return 2;
        }
        tf_write(1, buf, (unsigned)n);
        tf_nl(1);
    } else {
        char buf[48];
        date_fmt(buf, sizeof buf, "%F %R %Z", &f);
        tf_puts(1, buf);
        tf_nl(1);
    }
    return 0;
}
