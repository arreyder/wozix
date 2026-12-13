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

#include <stdint.h>   /* no libc: the core is freestanding on the 6502 */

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
    /* A2-640: clamp a corrupt kern to the window, like user/idle above. */
    uint32_t kern = (dkern > dt) ? dt : dkern;

    out->real_cs = (dt * 100u) / OBS_HZ;
    out->sys_cs = (kern * 100u) / OBS_HZ;
    out->user_cs = (user * 100u) / OBS_HZ;
    out->idle_cs = (idle * 100u) / OBS_HZ;
}

/* Unsigned decimal, no padding. Returns the length written (never >= cap). */
static __attribute__((noinline)) unsigned obs_fmt_u32(char *buf, unsigned cap, uint32_t v)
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
static __attribute__((noinline)) unsigned obs_fmt_cs(char *buf, unsigned cap, uint32_t cs)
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

/* ---- per-process table (SYS_KSTAT op 1, A2-633) ------------------------
 *
 * struct maux_kstat_proc carries pid, state, bank, parent, wchan, brk_pages,
 * open_fds and cpu_ticks -- and nothing else. There is no per-process syscall
 * counter in op 1, so none is shown; syscalls are the system-wide counter's
 * business. Slots are the kernel's PCB slots (MAUX_PCB_MAX 48), and a slot
 * with pid 0 or state UNUSED is not a live process.
 */
#define OBS_PROC_MAX 48u
#define OBS_PROC_UNUSED 0u
#define OBS_PROC_RUNNABLE 1u
#define OBS_PROC_RUNNING 2u
#define OBS_PROC_BLOCKED 3u
#define OBS_PROC_ZOMBIE 4u
#define OBS_PROC_STOPPED 5u

typedef struct {
    uint8_t pid;
    uint8_t state;
    uint8_t bank;
    uint8_t parent;
    uint8_t wchan;
    uint8_t brk_pages;
    uint8_t open_fds;
    uint8_t is_new;        /* appeared in this interval (no previous sample) */
    uint32_t cpu_ticks;    /* cumulative CPU ticks since the process started */
    uint32_t d_cpu;        /* ticks billed during the interval (obs_proc_diff) */
} obs_proc;

static inline const char *obs_proc_state(uint8_t st)
{
    switch (st) {
    case OBS_PROC_RUNNABLE:
        return "rdy";
    case OBS_PROC_RUNNING:
        return "run";
    case OBS_PROC_BLOCKED:
        return "blk";
    case OBS_PROC_ZOMBIE:
        return "zmb";
    case OBS_PROC_STOPPED:
        return "stp";
    default:
        return "?";
    }
}

/* Merge the current samples into the delta table: an existing pid gets
 * d_cpu = cur - prev (wrap-safe over 32 bits), a new pid gets its whole
 * cpu_ticks with is_new set, and a pid that is gone is dropped. Returns the
 * number of live processes now in `tab`. */
static inline unsigned obs_proc_diff(obs_proc *tab, unsigned n, const obs_proc *cur, unsigned ncur)
{
    unsigned i, j, out = 0;

    for (i = 0; i < ncur; ++i) {
        obs_proc e = cur[i];
        e.is_new = 1u;
        e.d_cpu = e.cpu_ticks;
        for (j = 0; j < n; ++j) {
            if (tab[j].pid != e.pid)
                continue;
            e.is_new = 0u;
            e.d_cpu = obs_delta(e.cpu_ticks, tab[j].cpu_ticks);
            break;
        }
        if (out < OBS_PROC_MAX)
            tab[out++] = e;
    }
    return out;
}

/* Busiest first; ties by pid so the order is deterministic run to run. */
static inline void obs_proc_sort(obs_proc *tab, unsigned n)
{
    unsigned i, j;

    for (i = 1; i < n; ++i) {
        obs_proc key = tab[i];
        j = i;
        while (j > 0 && (tab[j - 1].d_cpu < key.d_cpu ||
                         (tab[j - 1].d_cpu == key.d_cpu && tab[j - 1].pid > key.pid))) {
            tab[j] = tab[j - 1];
            --j;
        }
        tab[j] = key;
    }
}

/* CPU share of the interval in whole percent (0..100). */
static inline uint32_t obs_proc_pct(const obs_proc *p, uint32_t window_ticks)
{
    uint32_t pct = obs_muldiv32(p->d_cpu, 100u, window_ticks);

    return pct > 100u ? 100u : pct;
}

/* One process row, <= 80 columns:
 *   pid  st  bk  %cpu  cpu     d_cpu  fds  brk  wchan
 * Kept short on purpose: 40-column consoles truncate, so the two leftmost
 * fields are the ones that matter. */
static inline unsigned obs_proc_row(char *buf, unsigned cap, const obs_proc *p, uint32_t window_ticks)
{
    char cs[OBS_TIME_CAP];
    unsigned len = 0;

    len = obs_app(buf, len, cap, "  ");
    len = obs_app_u32(buf, len, cap, p->pid);
    len = obs_app(buf, len, cap, p->is_new ? "* " : "  ");
    len = obs_app(buf, len, cap, obs_proc_state(p->state));
    len = obs_app(buf, len, cap, " bk");
    len = obs_app_u32(buf, len, cap, p->bank);
    len = obs_app(buf, len, cap, "  ");
    len = obs_app_u32(buf, len, cap, obs_proc_pct(p, window_ticks));
    len = obs_app(buf, len, cap, "%  cpu ");
    /* A2-640: saturated 32-bit multiply, not a raw *100u that wraps past
     * ~42.9M ticks (~8.3 CPU-days at 60 Hz). */
    obs_fmt_cs(cs, sizeof cs, obs_muldiv32(p->cpu_ticks, 100u, OBS_HZ));
    {
        unsigned i = 0;
        while (cs[i] && len + 1u < cap)
            buf[len++] = cs[i++];
    }
    len = obs_app(buf, len, cap, "s d ");
    obs_fmt_cs(cs, sizeof cs, obs_muldiv32(p->d_cpu, 100u, OBS_HZ));
    {
        unsigned i = 0;
        while (cs[i] && len + 1u < cap)
            buf[len++] = cs[i++];
    }
    len = obs_app(buf, len, cap, "s  fds ");
    len = obs_app_u32(buf, len, cap, p->open_fds);
    len = obs_app(buf, len, cap, "  brk ");
    len = obs_app_u32(buf, len, cap, p->brk_pages);
    len = obs_app(buf, len, cap, "  w ");
    len = obs_app_u32(buf, len, cap, p->wchan);
    len = obs_app(buf, len, cap, "\n");
    buf[len < cap ? len : (cap ? cap - 1u : 0u)] = '\0';
    return len;
}

#define OBS_PROC_HEADER "  pid st bk  %cpu cpu      d_cpu   fds brk wchan\n"

static inline unsigned obs_proc_footer(char *buf, unsigned len, unsigned cap,
                                       unsigned n, unsigned shown)
{
    if (shown < n) {
        len = obs_app(buf, len, cap, "  ... ");
        len = obs_app_u32(buf, len, cap, n - shown);
        len = obs_app(buf, len, cap, " more\n");
    }
    len = obs_app(buf, len, cap, "  ");
    len = obs_app_u32(buf, len, cap, n);
    len = obs_app(buf, len, cap, " process(es); a * marks one that appeared this interval; "
                                 "op 1 has no per-process syscall counter\n");
    buf[len < cap ? len : (cap ? cap - 1u : 0u)] = '\0';
    return len;
}

/* The table: a header, the busiest `maxrows` processes, and a footer naming
 * how many were hidden. Returns the text length. */
static inline unsigned obs_proc_table(char *buf, unsigned cap, const obs_proc *tab, unsigned n,
                                      uint32_t window_ticks, unsigned maxrows)
{
    unsigned len = 0, i, shown = n;

    if (maxrows && shown > maxrows)
        shown = maxrows;
    len = obs_app(buf, len, cap, OBS_PROC_HEADER);
    for (i = 0; i < shown; ++i) {
        char row[96];
        unsigned rn = obs_proc_row(row, sizeof row, &tab[i], window_ticks), k = 0;
        while (k < rn && len + 1u < cap)
            buf[len++] = row[k++];
    }
    return obs_proc_footer(buf, len, cap, n, shown);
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
