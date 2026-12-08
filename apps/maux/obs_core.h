/* obs_core.h -- pure-C core for the M6 observability tools utime(1) and
 * iotop(1) (A2-631). No maux/llvm-mos dependency, no allocation, no floating
 * point: the whole thing compiles for the 6502 target and for the host test
 * with `gcc -Wall -Wextra -Werror`, and every routine is `static inline` so a
 * tool that uses only part of it pays nothing (and emits no unused warnings).
 *
 * All counters are 32-bit and delta math is subtraction of unsigned values,
 * so a wrap is handled by the C modular arithmetic: cur - prev is correct
 * across 0xFFFFFFFF -> 0 as long as no more than one wrap separates the two
 * samples (one wrap at 60 Hz is 2.2 years of ticks, or 4 GiB of I/O).
 */
#ifndef OBS_CORE_H
#define OBS_CORE_H

#include <stdint.h>

/* One SYS_KSTAT op-0 sample, field for field, in fixed widths. The kernel
 * struct uses `unsigned long` (32-bit on llvm-mos, 64-bit on the host), so the
 * tool copies each field into these before doing arithmetic. */
typedef struct {
    uint32_t ticks;        /* 60 Hz serviced ticks */
    uint32_t idle;         /* idle ticks */
    uint32_t kern;         /* ticks inside the kernel (K_NOSWITCH) */
    uint32_t switches;     /* scheduler switches */
    uint32_t syscalls;     /* syscall entries */
    uint32_t mli_reads;    /* ProDOS MLI READs */
    uint32_t mli_writes;   /* ProDOS MLI WRITEs */
    uint32_t pipe_reads;   /* pipe READs */
    uint32_t pipe_writes;  /* pipe WRITEs */
    uint16_t spawns;
    uint16_t forks;
    uint8_t banks_total;
    uint8_t banks_free;
    uint8_t banks_lazy;
    uint8_t pool_total;
    uint8_t pool_free;
    uint8_t oft_used;
    uint8_t oft_max;
    uint8_t pipes_used;
    uint8_t pipes_max;
    uint8_t timer_mode;
} obs_snap;

#define OBS_HZ 60u             /* SYS_KSTAT ticks are 60 Hz */
#define OBS_TIME_CAP 12u       /* "42949672.95" + NUL */

/* Wrap-safe delta: correct for any two samples less than one period apart. */
static inline uint32_t obs_delta(uint32_t cur, uint32_t prev)
{
    return cur - prev;
}

/* CPU split over a tick window, in hundredths of a second. `user` is the busy
 * time that is not kernel time, matching iostat(1)'s arithmetic; the clamps
 * keep a corrupted or partially-updated sample from underflowing. */
typedef struct {
    uint32_t real_cs;
    uint32_t user_cs;
    uint32_t sys_cs;
    uint32_t idle_cs;
} obs_cpu;

static inline void obs_cpu_split(uint32_t dt, uint32_t didle, uint32_t dkern, obs_cpu *out)
{
    uint32_t busy = (dt > didle) ? (dt - didle) : 0u;
    uint32_t user = (busy > dkern) ? (busy - dkern) : 0u;
    uint32_t idle = dt - busy;   /* = didle when the sample is consistent */

    out->real_cs = (dt * 100u) / OBS_HZ;
    out->sys_cs = (dkern * 100u) / OBS_HZ;
    out->user_cs = (user * 100u) / OBS_HZ;
    out->idle_cs = (idle * 100u) / OBS_HZ;
}

/* Unsigned decimal, no padding. Returns the length written (never >= cap). */
static inline unsigned obs_fmt_u32(char *buf, unsigned cap, uint32_t v)
{
    char tmp[10];
    unsigned n = 0, i;

    if (cap == 0)
        return 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < sizeof tmp);
    if (n > cap - 1u)
        n = cap - 1u;
    for (i = 0; i < n; ++i)
        buf[i] = tmp[n - 1u - i];
    buf[n] = '\0';
    return n;
}

/* Hundredths of a second as "S.CC" (e.g. 150 -> "1.50"). */
static inline unsigned obs_fmt_cs(char *buf, unsigned cap, uint32_t cs)
{
    char whole[12];
    unsigned n = obs_fmt_u32(whole, sizeof whole, cs / 100u);
    unsigned len = 0, i;

    for (i = 0; i < n && len + 1u < cap; ++i)
        buf[len++] = whole[i];
    if (len + 3u < cap) {
        buf[len++] = '.';
        buf[len++] = (char)('0' + (cs / 10u) % 10u);
        buf[len++] = (char)('0' + cs % 10u);
    }
    buf[len] = '\0';
    return len;
}

/* (a * b) / c in 32-bit arithmetic, saturating instead of wrapping. No 64-bit
 * multiply/divide: llvm-mos would call a libgcc routine for it, and on the
 * 6502 that costs more than the whole monitor. */
static inline uint32_t obs_muldiv32(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t q, r;

    if (c == 0u)
        return 0u;
    q = a / c;
    r = a % c;
    if (q > 0xFFFFFFFFu / b)
        return 0xFFFFFFFFu;
    return q * b + (r * b) / c;
}

/* A rate in hundredths of a unit per second, from a delta over dt ticks. */
static inline unsigned obs_fmt_per_sec(char *buf, unsigned cap, uint32_t delta, uint32_t dt)
{
    uint32_t cs = obs_muldiv32(delta, 100u * OBS_HZ, dt);
    return obs_fmt_cs(buf, cap, cs);
}

/* A percentage (integer, 0..100) from a delta over dt ticks. */
static inline unsigned obs_fmt_pct(char *buf, unsigned cap, uint32_t delta, uint32_t dt)
{
    uint32_t p = obs_muldiv32(delta, 100u, dt);
    if (p > 100u)
        p = 100u;
    return obs_fmt_u32(buf, cap, p);
}

/* Parse a non-negative decimal that must fit in 32 bits. 0 ok, -1 bad. */
static inline int obs_parse_u32(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    unsigned n = 0;

    if (!s || *s == '\0')
        return -1;
    for (; *s; ++s, ++n) {
        unsigned d;
        if (*s < '0' || *s > '9')
            return -1;
        d = (unsigned)(*s - '0');
        if (v > (0xFFFFFFFFu - d) / 10u)
            return -1;                 /* overflow */
        v = v * 10u + d;
    }
    if (n == 0)
        return -1;
    *out = v;
    return 0;
}

/* Parse an interval/count that must be >= 1 (iotop -d / -n). 0 ok, -1 bad. */
static inline int obs_parse_pos(const char *s, uint32_t *out)
{
    uint32_t v;

    if (obs_parse_u32(s, &v) != 0 || v == 0u)
        return -1;
    *out = v;
    return 0;
}

/* utime's exit code from maux_wait's status byte: 0..127 pass through, and a
 * killed child (0x80 | signo) becomes 128 + signo, the shell convention. */
static inline int obs_child_exit(uint32_t status)
{
    uint32_t s = status & 0xFFu;

    if (s >= 0x80u)
        return 128 + (int)(s & 0x7Fu);
    return (int)s;
}

/* utime's report body, formatted into `buf` (NUL-terminated, never over cap).
 * Kept here so the host test asserts the exact text the target prints. */
static inline unsigned obs_utime_report(char *buf, unsigned cap, const obs_snap *a, const obs_snap *b,
                                        uint32_t child_ticks, uint32_t child_status)
{
    obs_cpu c;
    char cs[OBS_TIME_CAP];
    char num[12];
    uint32_t dt = obs_delta(b->ticks, a->ticks);
    unsigned len = 0;

    obs_cpu_split(dt, obs_delta(b->idle, a->idle), obs_delta(b->kern, a->kern), &c);

#define EMIT(str)                                                  \
    do {                                                           \
        const char *p_ = (str);                                    \
        while (*p_ && len + 1u < cap)                              \
            buf[len++] = *p_++;                                    \
    } while (0)
    EMIT("real ");
    obs_fmt_cs(cs, sizeof cs, c.real_cs);
    EMIT(cs);
    EMIT("  user ");
    obs_fmt_cs(cs, sizeof cs, c.user_cs);
    EMIT(cs);
    EMIT("  sys ");
    obs_fmt_cs(cs, sizeof cs, c.sys_cs);
    EMIT(cs);
    EMIT("  idle ");
    obs_fmt_cs(cs, sizeof cs, c.idle_cs);
    EMIT(cs);
    EMIT("  (");
    obs_fmt_u32(num, sizeof num, dt);
    EMIT(num);
    EMIT(" ticks)");

    EMIT("\nsyscalls ");
    obs_fmt_u32(num, sizeof num, obs_delta(b->syscalls, a->syscalls));
    EMIT(num);
    EMIT("  switches ");
    obs_fmt_u32(num, sizeof num, obs_delta(b->switches, a->switches));
    EMIT(num);

    EMIT("\ndisk r/w ");
    obs_fmt_u32(num, sizeof num, obs_delta(b->mli_reads, a->mli_reads));
    EMIT(num);
    EMIT("/");
    obs_fmt_u32(num, sizeof num, obs_delta(b->mli_writes, a->mli_writes));
    EMIT(num);
    EMIT("  pipe r/w ");
    obs_fmt_u32(num, sizeof num, obs_delta(b->pipe_reads, a->pipe_reads));
    EMIT(num);
    EMIT("/");
    obs_fmt_u32(num, sizeof num, obs_delta(b->pipe_writes, a->pipe_writes));
    EMIT(num);

    EMIT("\nchild ");
    obs_fmt_u32(num, sizeof num, child_ticks);
    EMIT(num);
    EMIT(" ticks  status ");
    obs_fmt_u32(num, sizeof num, child_status);
    EMIT(num);
    EMIT("\n");
#undef EMIT
    buf[len < cap ? len : (cap ? cap - 1u : 0u)] = '\0';
    return len;
}

/* ---- append helpers + the iotop row (pure C, host-testable) ------------- */

static inline unsigned obs_app(char *buf, unsigned len, unsigned cap, const char *s)
{
    while (*s && len + 1u < cap)
        buf[len++] = *s++;
    return len;
}

static inline unsigned obs_app_u32(char *buf, unsigned len, unsigned cap, uint32_t v)
{
    char t[12];
    unsigned n = obs_fmt_u32(t, sizeof t, v), i;

    for (i = 0; i < n && len + 1u < cap; ++i)
        buf[len++] = t[i];
    return len;
}

static inline unsigned obs_app_cs(char *buf, unsigned len, unsigned cap, uint32_t cs)
{
    char t[OBS_TIME_CAP];
    unsigned n = obs_fmt_cs(t, sizeof t, cs), i;

    for (i = 0; i < n && len + 1u < cap; ++i)
        buf[len++] = t[i];
    return len;
}

static inline unsigned obs_app_rate(char *buf, unsigned len, unsigned cap, uint32_t delta, uint32_t dt)
{
    char t[OBS_TIME_CAP];
    unsigned n = obs_fmt_per_sec(t, sizeof t, delta, dt), i;

    for (i = 0; i < n && len + 1u < cap; ++i)
        buf[len++] = t[i];
    return len;
}

/* Whole-percent helper for the CPU split (the split is already in hundredths). */
static inline uint32_t obs_cs_pct(uint32_t cs, uint32_t dt)
{
    return obs_muldiv32(cs, 100u, dt ? dt * 100u : 1u);
}

/* One iotop sample line. `first` uses the since-boot totals (like iostat(1));
 * otherwise every value is a delta from `a` to `b`. Returns the length. */
static inline unsigned obs_iotop_row(char *buf, unsigned cap, const obs_snap *a, const obs_snap *b, int first)
{
    uint32_t dt = first ? b->ticks : obs_delta(b->ticks, a->ticks);
    uint32_t drd = first ? b->mli_reads : obs_delta(b->mli_reads, a->mli_reads);
    uint32_t dwr = first ? b->mli_writes : obs_delta(b->mli_writes, a->mli_writes);
    uint32_t dprd = first ? b->pipe_reads : obs_delta(b->pipe_reads, a->pipe_reads);
    uint32_t dpwr = first ? b->pipe_writes : obs_delta(b->pipe_writes, a->pipe_writes);
    uint32_t dsys = first ? b->syscalls : obs_delta(b->syscalls, a->syscalls);
    uint32_t dsw = first ? b->switches : obs_delta(b->switches, a->switches);
    obs_cpu c;
    unsigned len = 0;

    obs_cpu_split(dt, first ? b->idle : obs_delta(b->idle, a->idle),
                  first ? b->kern : obs_delta(b->kern, a->kern), &c);

    len = obs_app(buf, len, cap, "t=");
    len = obs_app_cs(buf, len, cap, c.real_cs);
    len = obs_app(buf, len, cap, "s cpu ");
    len = obs_app_u32(buf, len, cap, obs_cs_pct(c.user_cs, dt));
    len = obs_app(buf, len, cap, "% user ");
    len = obs_app_u32(buf, len, cap, obs_cs_pct(c.sys_cs, dt));
    len = obs_app(buf, len, cap, "% sys ");
    len = obs_app_u32(buf, len, cap, obs_cs_pct(c.idle_cs, dt));
    len = obs_app(buf, len, cap, "% idle");

    len = obs_app(buf, len, cap, "  disk r/w ");
    len = obs_app_rate(buf, len, cap, drd, dt);
    len = obs_app(buf, len, cap, "/");
    len = obs_app_rate(buf, len, cap, dwr, dt);
    len = obs_app(buf, len, cap, "  pipe r/w ");
    len = obs_app_rate(buf, len, cap, dprd, dt);
    len = obs_app(buf, len, cap, "/");
    len = obs_app_rate(buf, len, cap, dpwr, dt);

    len = obs_app(buf, len, cap, "  syscalls/s ");
    len = obs_app_rate(buf, len, cap, dsys, dt);
    len = obs_app(buf, len, cap, "  switches/s ");
    len = obs_app_rate(buf, len, cap, dsw, dt);

    len = obs_app(buf, len, cap, "  banks ");
    len = obs_app_u32(buf, len, cap, b->banks_free);
    len = obs_app(buf, len, cap, "/");
    len = obs_app_u32(buf, len, cap, b->banks_total);
    len = obs_app(buf, len, cap, " free (lazy ");
    len = obs_app_u32(buf, len, cap, b->banks_lazy);
    len = obs_app(buf, len, cap, ", pool ");
    len = obs_app_u32(buf, len, cap, b->pool_free);
    len = obs_app(buf, len, cap, "/");
    len = obs_app_u32(buf, len, cap, b->pool_total);
    len = obs_app(buf, len, cap, ")");

    len = obs_app(buf, len, cap, "  oft ");
    len = obs_app_u32(buf, len, cap, b->oft_used);
    len = obs_app(buf, len, cap, "/");
    len = obs_app_u32(buf, len, cap, b->oft_max);
    len = obs_app(buf, len, cap, "  pipes ");
    len = obs_app_u32(buf, len, cap, b->pipes_used);
    len = obs_app(buf, len, cap, "/");
    len = obs_app_u32(buf, len, cap, b->pipes_max);
    len = obs_app(buf, len, cap, "\n");
    buf[len < cap ? len : (cap ? cap - 1u : 0u)] = '\0';
    return len;
}

#endif /* OBS_CORE_H */
