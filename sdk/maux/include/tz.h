/* tz.h -- lightweight POSIX TZ parsing and local-time helpers (A2-1637).
 *
 * One tiny, 16-bit-safe timezone layer for the maux userland: the kernel RTC
 * stays UTC (0 kernel bytes), and every tool that prints or matches wall-clock
 * time converts through here.
 *
 *   maux_tz_load(&tz, spec, cap)   $TZ, then /etc/timezone, then UTC
 *   maux_tz_offset(&tz, t)         seconds EAST of UTC at epoch t (DST aware)
 *   maux_tz_abbr(&tz, t)           "CST" / "CDT" / "UTC" ...
 *   maux_tz_localtime(&tz, t, ...) civil fields in local time
 *
 * The grammar is POSIX (IEEE 1003.1) plus the bare-offset extension:
 *
 *   std offset [dst [offset] [, start [/time], end [/time]]]
 *
 *   std/dst   3..7 ASCII letters; "UTC", "GMT" and "UT" are zone names.
 *   offset    [+-]hh[:mm[:ss]], hours 0..24.  POSIX sign: the value is
 *             ADDED to local time to get UTC, so EST5 is UTC-5 and UTC-6
 *             is UTC+6.  The bare forms "+02:00" / "-05:00" (no name) are
 *             an extension with the intuitive sign: EAST of UTC.
 *   start,end Jn (1..365, no leap day), n (0..365, leap counted),
 *             Mm.w.d (month 1..12, week 1..5, day 0=Sun..6) with the
 *             optional /time local wall clock (default 02:00:00).
 *   rules     omitted with a dst name: the US default M3.2.0,M11.1.0.
 *
 * Invalid strings are rejected (maux_tz_parse < 0); the loader then falls
 * back to UTC, never to garbage.  Seconds are truncated to minutes where the
 * caller's clock has no seconds (ProDOS keeps minute resolution).
 */
#ifndef MAUX_TZ_H
#define MAUX_TZ_H

#define MAUX_TZ_ABBR_MAX 8      /* "UTC", "CST", "AEST" + NUL */
#define MAUX_TZ_SPEC_MAX 64     /* a TZ string longer than this is rejected */

/* Where the effective zone came from (maux_tz_load). */
#define MAUX_TZ_FROM_ENV   0    /* a valid $TZ */
#define MAUX_TZ_FROM_FILE  1    /* a valid /etc/timezone */
#define MAUX_TZ_FROM_UTC   2    /* unset/empty/unreadable: UTC default */
#define MAUX_TZ_FROM_BAD   3    /* present but invalid: UTC default */

struct maux_tz_rule {
    unsigned char kind;         /* 0 = n, 1 = Jn, 2 = Mm.w.d */
    unsigned char mon;          /* kind 2: 1..12 */
    unsigned char week;         /* kind 2: 1..5 (5 = last) */
    unsigned char dow;          /* kind 2: 0 = Sunday */
    int day;                    /* kind 0/1: n (leap counted) / J n */
    long at;                    /* seconds after local midnight */
};

struct maux_tz {
    char std[MAUX_TZ_ABBR_MAX];
    char dst[MAUX_TZ_ABBR_MAX];
    long std_off;               /* seconds east of UTC */
    long dst_off;               /* seconds east of UTC when DST */
    unsigned char has_dst;
    struct maux_tz_rule start;  /* std -> dst */
    struct maux_tz_rule end;    /* dst -> std */
};

/* Parse one TZ string. Returns 0, or -1 on any malformed input. */
int maux_tz_parse(struct maux_tz *tz, const char *spec);

/* Parse a bare "+02:00" / "-05:00" (no name) as an east-of-UTC offset. */
int maux_tz_parse_bare(const char *spec, struct maux_tz *tz);

/* UTC, no DST. */
void maux_tz_utc(struct maux_tz *tz);

/* Seconds east of UTC at epoch t (DST aware). */
long maux_tz_offset(const struct maux_tz *tz, long t);

/* 1 when t is in DST. */
int maux_tz_isdst(const struct maux_tz *tz, long t);

/* "CST" / "CDT" / "UTC" ... (never NULL). */
const char *maux_tz_abbr(const struct maux_tz *tz, long t);

/* Read $TZ (0 when unset/empty) or a file, trimmed into out[cap]. */
int maux_tz_read_env(char *out, unsigned cap);
int maux_tz_read_file(const char *path, char *out, unsigned cap);

/* Resolve the effective zone: $TZ, then path (use MAUX_TZ_FILE), then UTC.
 * spec[cap] gets the trimmed string actually used (empty for the default).
 * Returns MAUX_TZ_FROM_*. */
#define MAUX_TZ_FILE "/etc/timezone"
int maux_tz_load_path(struct maux_tz *tz, const char *path,
                      char *spec, unsigned cap);

/* maux_tz_load_path with /etc/timezone. */
int maux_tz_load(struct maux_tz *tz, char *spec, unsigned cap);

/* Civil fields of a UTC epoch (no zone applied).  Any pointer may be NULL. */
void maux_tz_civil(long t, int *year, int *mon, int *day, int *hour,
                   int *min, int *sec, int *wday, int *yday);

/* Civil fields of the local time at epoch t. */
void maux_tz_localtime(const struct maux_tz *tz, long t, int *year, int *mon,
                       int *day, int *hour, int *min, int *sec, int *wday,
                       int *yday);

#endif /* MAUX_TZ_H */
