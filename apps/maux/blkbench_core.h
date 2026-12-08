/* blkbench_core.h -- pure-C option/rate formatter for blkbench(1) (A2-653).
 *
 * Integer-only on purpose: the 6502 has no FPU and the kernel tick is 60 Hz,
 * so rates are computed as bytes*60/ticks with a zero-tick guard. No SDK
 * calls, so the host tests run the target's exact arithmetic and strings.
 */
#ifndef BLKBENCH_CORE_H
#define BLKBENCH_CORE_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define BB_DEF_KB 16UL     /* default transfer size: 16 KiB */
#define BB_DEF_BS 512UL    /* default block size: one ProDOS/Minix block */
#define BB_MAX_BS 4096UL   /* one BSS staging buffer on the target */
#define BB_MAX_KB 16384UL  /* 16 MiB cap: keeps bytes*60 inside 32 bits */

/* Decimal parse, no sign, no whitespace. Returns 1 and sets *out on a clean
 * non-empty run of digits; 0 on anything else or an oversized value. */
static inline int bb_parse_u32(const char *s, unsigned long *out)
{
    unsigned long v = 0;
    if (!s || !*s)
        return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return 0;
        v = v * 10UL + (unsigned long)(*s - '0');
        if (v > 0xFFFFFUL)
            return 0;
    }
    *out = v;
    return 1;
}

/* Bytes per second from a byte count and a 60 Hz tick delta. A zero delta
 * (transfer finished inside one tick) reports 0 rather than dividing by 0;
 * callers print the "too fast to time" wording. */
static inline unsigned long bb_bps(unsigned long bytes, unsigned long ticks)
{
    if (ticks == 0)
        return 0;
    return bytes * 60UL / ticks;
}

static inline unsigned long bb_kibs(unsigned long bytes, unsigned long ticks)
{
    if (ticks == 0)
        return 0;
    return bytes * 60UL / (1024UL * ticks);
}

/* "0.250 s" from a 60 Hz tick delta (3 decimal places, no float). */
static inline int bb_fmt_secs(unsigned long ticks, char *out, unsigned int cap)
{
    int n;
    unsigned long ms;
    if (!out || cap == 0)
        return 0;
    ms = ticks * 1000UL / 60UL;
    n = snprintf(out, cap, "%lu.%03lu s", ms / 1000UL, ms % 1000UL);
    return n < 0 ? 0 : n;
}

/* "12 KiB/s (12288 B/s)", or "unmeasurable (0 ticks)" for a zero delta. */
static inline int bb_fmt_rate(unsigned long bytes, unsigned long ticks, char *out, unsigned int cap)
{
    int n;
    if (!out || cap == 0)
        return 0;
    if (ticks == 0)
        n = snprintf(out, cap, "unmeasurable (0 ticks)");
    else
        n = snprintf(out, cap, "%lu KiB/s (%lu B/s)", bb_kibs(bytes, ticks), bb_bps(bytes, ticks));
    return n < 0 ? 0 : n;
}

/* Create the benchmark temp file. O_EXCL (not O_TRUNC) so a pre-existing
 * file -- including a symlink of that name -- is never truncated: open
 * fails with EEXIST and the caller refuses instead of destroying it.
 * Returns the fd, or -1 with errno set. Uses only POSIX open, so the host
 * test exercises the target's exact call. */
static inline int bb_open_tmp(const char *tmp)
{
    return open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0644);
}

#endif /* BLKBENCH_CORE_H */
