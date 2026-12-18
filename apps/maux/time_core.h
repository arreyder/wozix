/* time_core.h -- pure core for /bin/time (A2-1645).
 *
 * The guest passes 60 Hz kernel tick samples; the report is the POSIX
 * `time -p` form (`real`/`user`/`sys` to 0.01 s) or a one-line concise
 * form.  Everything is 32-bit-lane arithmetic so a counter wrap between
 * two samples is just an unsigned subtraction, and the host unit test can
 * force both the 16-bit-lane overflow and the 32-bit wrap.
 */
#ifndef MAUX_TIME_CORE_H
#define MAUX_TIME_CORE_H

#include <stdint.h>

/* Centiseconds elapsed between two 60 Hz tick samples (wrap-safe).
 * (t % 60) * 100 <= 5,900; sec * 100 wraps only past ~497 days. */
static inline uint32_t tc_cs(uint32_t end, uint32_t start)
{
    uint32_t t = (uint32_t)(end - start);

    return (t / 60u) * 100u + (t % 60u) * 100u / 60u;
}

/* "S.CC" (seconds, two decimals) into buf (12 bytes is enough);
 * returns the length written. */
static inline unsigned tc_fmt(uint32_t cs, char *buf)
{
    char tmp[12];
    uint32_t sec = cs / 100u, frac = cs % 100u;
    unsigned n = 0, i;

    if (sec == 0)
        tmp[n++] = '0';
    else
        while (sec) {
            tmp[n++] = (char)('0' + sec % 10u);
            sec /= 10u;
        }
    for (i = n; i > 0; i--)
        buf[n - i] = tmp[i - 1];
    buf[n++] = '.';
    buf[n++] = (char)('0' + frac / 10u);
    buf[n++] = (char)('0' + frac % 10u);
    buf[n] = '\0';
    return n;
}

/* Render the whole report (no trailing newline) into buf; returns the
 * length, or 0 when cap is too small (buf gets an empty string).
 * posix != 0: "real X.XX\nuser X.XX\nsys X.XX";
 * else:        "real X.XX  user X.XX  sys X.XX". */
static inline unsigned tc_render(uint32_t real_cs, uint32_t user_cs, uint32_t sys_cs,
                                 int posix, char *buf, unsigned cap)
{
    char r[12], u[12], s[12];
    unsigned n = 0, i;

    tc_fmt(real_cs, r);
    tc_fmt(user_cs, u);
    tc_fmt(sys_cs, s);
    if (cap == 0)
        return 0;
    buf[0] = '\0';
    /* 5+11 + 6+11 + 5+11 = 49 for the POSIX form; the concise form is
     * shorter.  Build at full length first so a short cap fails cleanly. */
    {
        char out[56];
        unsigned m = 0;
        const char *parts[8];
        unsigned np = 0;

        parts[np++] = "real ";
        parts[np++] = r;
        if (posix) {
            parts[np++] = "\nuser ";
            parts[np++] = u;
            parts[np++] = "\nsys ";
            parts[np++] = s;
        } else {
            parts[np++] = "  user ";
            parts[np++] = u;
            parts[np++] = "  sys ";
            parts[np++] = s;
        }
        for (i = 0; i < np; i++) {
            const char *p = parts[i];
            while (*p)
                out[m++] = *p++;
        }
        out[m] = '\0';
        if (m + 1 > sizeof out || m + 1 > cap)
            return 0;
        for (i = 0; i <= m; i++)
            buf[i] = out[i];
        n = m;
    }
    return n;
}

#endif
