/* watch_core.h -- interval parsing for watch (A2-1070). No SDK calls.
 *
 * The interval is decimal seconds with at most one fractional digit, from
 * 0.1 to 3600 (usleep takes an unsigned long: 3600 s is 3.6e9 us, inside
 * the 32-bit range). No float, so "-n 0.5" becomes 500000 us exactly.
 */
#ifndef WATCH_CORE_H
#define WATCH_CORE_H

#define WT_MAX_SECS 3600

/* 0 and *us on success, -1 on anything else (empty, sign, two fractional
 * digits, a value over WT_MAX_SECS, trailing junk). */
static inline int wt_interval(const char *s, unsigned long *us)
{
    unsigned long secs = 0, tenths = 0;
    int i = 0, have = 0;

    if (!s || !s[0])
        return -1;
    while (s[i] >= '0' && s[i] <= '9') {
        secs = secs * 10 + (unsigned long)(s[i] - '0');
        have = 1;
        i++;
        if (secs > WT_MAX_SECS)
            return -1;
    }
    if (s[i] == '.') {
        i++;
        if (s[i] < '0' || s[i] > '9')
            return -1;
        tenths = (unsigned long)(s[i] - '0');
        have = 1;
        i++;
    }
    if (!have || s[i] || (secs == 0 && tenths == 0))
        return -1;
    if (secs > WT_MAX_SECS || (secs == WT_MAX_SECS && tenths))
        return -1;
    *us = secs * 1000000UL + tenths * 100000UL;
    return 0;
}

#endif /* WATCH_CORE_H */
