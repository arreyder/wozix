/* tzset -- show, validate and set the system timezone (A2-1637).
 *
 *   tzset                 show $TZ, /etc/timezone and the effective zone
 *   tzset TZSPEC          validate TZSPEC and write it to /etc/timezone
 *   tzset -q TZSPEC       validate only (no output); exit status says why
 *   tzset -h | --help     this help (exit 0)
 *
 * The zone grammar is sdk/maux/include/tz.h: POSIX std offset [dst [offset]
 * [,start,end]] (CST6CDT, EST5EDT, UTC-6, CET-1CEST,M3.5.0,M10.5.0/3) plus
 * the bare +02:00 / -05:00 offset extension.  /etc/timezone is written
 * through a same-directory temp file + rename, so a torn write can never
 * leave an unreadable zone behind.  The kernel RTC is untouched (UTC).
 */
#include <fcntl.h>
#include <stdio.h>      /* rename/remove declarations (not the mini-stdio) */
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>

#include <tinyfmt.h>

#include "tz.h"
#include "date_core.h"

static const char *source_name(int src)
{
    switch (src) {
    case MAUX_TZ_FROM_ENV:  return "$TZ";
    case MAUX_TZ_FROM_FILE: return "/etc/timezone";
    case MAUX_TZ_FROM_BAD:  return "default (invalid zone)";
    default:                return "default (UTC)";
    }
}

static void line2(const char *label, const char *value)
{
    tf_puts(1, label);
    tf_puts(1, value[0] ? value : "(unset)");
    tf_nl(1);
}

/* "YYYY-MM-DD HH:MM:SS ABBR (UTC+HH:MM)" for the effective zone, when a
 * clock answers; nothing without one (a clockless IIe). */
static void show_now(const struct maux_tz *tz)
{
    struct date_fields f;
    const char *abbr;
    time_t now = time(0);
    char buf[64];
    unsigned k;

    if (now == (time_t)-1 || now == 0)
        return;
    maux_tz_localtime(tz, (long)now, &f.year, &f.mon, &f.day, &f.hour, &f.min,
                      &f.sec, &f.wday, &f.yday);
    f.epoch = (long)now;
    f.off = maux_tz_offset(tz, (long)now);
    abbr = maux_tz_abbr(tz, (long)now);
    for (k = 0; abbr[k] && k + 1 < sizeof f.abbr; k++)
        f.abbr[k] = abbr[k];
    f.abbr[k] = '\0';
    tf_puts(1, "now:           ");
    date_fmt(buf, sizeof buf, "%F %T %Z", &f);
    tf_puts(1, buf);
    /* " (UTC-05:00)": %z prints +HHMM; the colon reads better here. */
    {
        long a = f.off < 0 ? -f.off : f.off;
        unsigned hh = (unsigned)(a / 3600), mm = (unsigned)((a % 3600) / 60);
        char ob[16];
        int n = 0;
        ob[n++] = ' ';
        ob[n++] = '('; ob[n++] = 'U'; ob[n++] = 'T'; ob[n++] = 'C';
        ob[n++] = f.off < 0 ? '-' : '+';
        ob[n++] = (char)('0' + (hh / 10) % 10);
        ob[n++] = (char)('0' + hh % 10);
        ob[n++] = ':';
        ob[n++] = (char)('0' + (mm / 10) % 10);
        ob[n++] = (char)('0' + mm % 10);
        ob[n++] = ')';
        ob[n] = '\0';
        tf_puts(1, ob);
    }
    tf_nl(1);
}

static void show(void)
{
    char env[MAUX_TZ_SPEC_MAX], file[MAUX_TZ_SPEC_MAX], spec[MAUX_TZ_SPEC_MAX];
    struct maux_tz tz;
    int src;

    if (maux_tz_read_env(env, sizeof env) != 0)
        env[0] = '\0';
    if (maux_tz_read_file(MAUX_TZ_FILE, file, sizeof file) != 0)
        file[0] = '\0';
    src = maux_tz_load(&tz, spec, sizeof spec);
    line2("$TZ:           ", env);
    line2("/etc/timezone: ", file);
    tf_puts(1, "effective:     ");
    tf_puts(1, spec[0] ? spec : "UTC");
    tf_puts(1, " (from ");
    tf_puts(1, source_name(src));
    tf_puts(1, ")\n");
    show_now(&tz);
}

/* Write spec + '\n' to /etc/timezone via temp + rename. */
static int write_zone(const char *spec)
{
    const char *tmp = "/etc/timezone.tmp";
    unsigned n = (unsigned)strlen(spec);
    int fd, ok;

    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        tf_puts(2, "tzset: cannot write /etc/timezone.tmp\n");
        return 1;
    }
    ok = write(fd, spec, n) == (int)n && write(fd, "\n", 1) == 1;
    if (close(fd) != 0)
        ok = 0;
    if (!ok || rename(tmp, MAUX_TZ_FILE) != 0) {
        remove(tmp);
        tf_puts(2, "tzset: cannot update /etc/timezone\n");
        return 1;
    }
    return 0;
}

static void help(void)
{
    tf_puts(1,
            "usage: tzset [-q] [TZSPEC]\n"
            "       tzset -h | --help\n"
            "  no TZSPEC  show $TZ, /etc/timezone and the effective zone\n"
            "  TZSPEC     validate and write it to /etc/timezone\n"
            "  -q         quiet: validate only, the exit status answers\n"
            "TZSPEC is POSIX: CST6CDT, EST5EDT, UTC, UTC-6, UTC+2,\n"
            "+02:00, -05:00, CET-1CEST,M3.5.0,M10.5.0/3, ...\n");
}

int main(int argc, char *argv[])
{
    const char *spec = 0;
    int quiet = 0, i;
    struct maux_tz tz;

    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            help();
            return 0;
        }
        if (strcmp(a, "-q") == 0) {
            quiet = 1;
            continue;
        }
        if (spec) {
            help();
            return 2;
        }
        spec = a;                       /* "-05:00" is a spec, not an option */
    }
    if (!spec) {
        show();
        return 0;
    }
    if (maux_tz_parse(&tz, spec) != 0 && maux_tz_parse_bare(spec, &tz) != 0) {
        if (!quiet) {
            tf_puts(2, "tzset: invalid TZ '");
            tf_puts(2, spec);
            tf_puts(2, "'\n");
        }
        return 2;
    }
    if (write_zone(spec) != 0)
        return 1;
    if (!quiet) {
        tf_puts(1, "/etc/timezone: ");
        tf_puts(1, spec);
        tf_nl(1);
        show_now(&tz);
    }
    return 0;
}
