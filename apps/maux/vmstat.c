/* vmstat -- report RamWorks memory, IPC, I/O, scheduler, and CPU statistics
 *   vmstat [delay [count]]
 * First line shows cumulative counts since boot; subsequent lines show
 * interval deltas measured via SYS_KSTAT (patch 0008). */
#include <errno.h>
#include <kstat.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cli_help.h"
#include "tinyfmt.h"

#define VS_USAGE "usage: vmstat [delay [count]]\n"

/* A2-1770: manual field formatting into one row buffer + one write().
 * The printf("%2u %2u %6lu ...") form re-parsed its format string every
 * row and ministdio flushed per call; fields now render with the same
 * widths via /100 pair-table digits (pattern #40 family). */
static const char vs_dec2[201] =
    "00010203040506070809"
    "10111213141516171819"
    "20212223242526272829"
    "30313233343536373839"
    "40414243444546474849"
    "50515253545556575859"
    "60616263646566676869"
    "70717273747576777879"
    "80818283848586878889"
    "90919293949596979899";
/* A2-1851: the reachable worst row (all nine counter fields at their
 * 10-digit 32-bit maximum plus separators) is ~140 B, so 192 covers it
 * with margin; vs_ch also flushes rather than overrun if a field ever
 * grows.  The old 160-byte buffer with an unbounded index had no such
 * guard (defensive: the reachable row fit, but nothing enforced it). */
static char vs_buf[192];
static unsigned vs_len;

static void vs_flush(void);

/* The row builder is the hot loop (~15% of the vmstat bench in vs_ch);
 * always_inline removes a call per emitted digit. */
static __attribute__((always_inline)) inline void vs_ch(char c)
{
    if (vs_len == sizeof vs_buf)
        vs_flush();
    vs_buf[vs_len++] = c;
}

/* unsigned long right-aligned in width (space padded), printf %<w>lu.
 * A2-1851: values that fit 16 bits use 16-bit / and % (once the bench
 * workload stopped doing its own 32-bit math, the division helpers were
 * the largest libcall group in the profile: __udivmodhi4 11.5% +
 * __udivmodsi4 6.7% + __udivsi3 6.1% + __mulsi3 5%), and the low 16 bits
 * are the common case for every field. */
static void vs_u(unsigned long v, int width)
{
    char d[20];
    int nd = 0, pad;
    if (v == 0) {
        d[nd++] = '0';
    } else if (v <= 0xFFFFUL) {
        unsigned u = (unsigned)v;
        while (u >= 100U) {
            unsigned q = u / 100U;
            unsigned r = u % 100U;
            d[nd++] = vs_dec2[r * 2 + 1];
            d[nd++] = vs_dec2[r * 2];
            u = q;
        }
        if (u >= 10U) {
            d[nd++] = vs_dec2[u * 2 + 1];
            d[nd++] = vs_dec2[u * 2];
        } else {
            d[nd++] = (char)('0' + (int)u);
        }
    } else {
        while (v >= 100UL) {
            unsigned long q = v / 100UL;
            unsigned r = (unsigned)(v % 100UL);
            d[nd++] = vs_dec2[r * 2 + 1];
            d[nd++] = vs_dec2[r * 2];
            v = q;
        }
        if (v >= 10UL) {
            unsigned r = (unsigned)v;
            d[nd++] = vs_dec2[r * 2 + 1];
            d[nd++] = vs_dec2[r * 2];
        } else {
            d[nd++] = (char)('0' + (int)v);
        }
    }
    pad = width - nd;
    while (pad-- > 0)
        vs_ch(' ');
    while (nd > 0)
        vs_ch(d[--nd]);
}

static void vs_flush(void)
{
    if (vs_len) {
        if (write(1, vs_buf, vs_len) < 0) {}
        vs_len = 0;
    }
}

static void count_procs(unsigned *r_out, unsigned *b_out)
{
    unsigned r = 0, b = 0;
    unsigned char slot;
    struct maux_pstat ps;
    for (slot = 0; slot < MAUX_PCB_MAX; ++slot) {
        if (maux_pstat(slot, &ps) == 0 && ps.state != MAUX_PCB_UNUSED) {
            if (ps.state == MAUX_PCB_RUNNING || ps.state == MAUX_PCB_RUNNABLE)
                ++r;
            else if (ps.state == MAUX_PCB_BLOCKED)
                ++b;
        }
    }
    *r_out = r;
    *b_out = b;
}

/* A2-1851: percentage without the (dus * 100UL) 32-bit overflow; the
 * large-d branch keeps the quotient in range by dividing first. */
static unsigned vs_pct(unsigned long n, unsigned long d)
{
    if (d == 0)
        return 0;
    if (d <= 42949672UL)
        return (unsigned)((n * 100UL) / d);
    return (unsigned)(n / (d / 100UL));
}

/* A2-1851: strict decimal for delay/count.  atoi() silently read garbage
 * as 0 and (unsigned) wrapped values above 65535. */
static int vs_num(const char *s, unsigned long *out)
{
    unsigned long v = 0;
    if (!s || !*s)
        return -1;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9')
            return -1;
        v = v * 10UL + (unsigned long)(*s - '0');
        if (v > 1000000000UL)
            return -1;
    }
    *out = v;
    return 0;
}

int main(int argc, char *argv[])
{
    unsigned long delay = 1, count = 0, iter = 0;
    struct maux_kstat_sys prev, cur;
    int have_prev = 0;
    unsigned long v;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, VS_USAGE);
        return 0;
    }
    if (argc > 3) {
        tf_puts(2, VS_USAGE);
        return 2;
    }
    if (argc >= 2) {
        /* delay must fit the SDK's 16-bit sleep(); 0 used to be silently
         * replaced by 1, garbage by 0-then-1. */
        if (vs_num(argv[1], &v) != 0 || v == 0 || v > 65535UL) {
            tf_puts(2, "vmstat: invalid delay '");
            tf_puts(2, argv[1]);
            tf_puts(2, "'\n");
            tf_puts(2, VS_USAGE);
            return 2;
        }
        delay = v;
        if (argc >= 3) {
            if (vs_num(argv[2], &v) != 0 || v == 0) {
                tf_puts(2, "vmstat: invalid count '");
                tf_puts(2, argv[2]);
                tf_puts(2, "'\n");
                tf_puts(2, VS_USAGE);
                return 2;
            }
            count = v;
        }
    }

    {
        static const char hdr1[] = "procs -----------memory(KiB)---------- ------io------ ----system---- ----cpu----\n";
        static const char hdr2[] = " r  b   free  cache   pool   used    rd   wr  prd  pwr   in    cs    sy us sy id\n";
        (void)write(1, hdr1, (unsigned)(sizeof hdr1 - 1));
        (void)write(1, hdr2, (unsigned)(sizeof hdr2 - 1));
    }

    for (;;) {
        unsigned r = 0, b = 0;
        unsigned proc_tot, proc_used;
        unsigned long dt, didle, dkern, dsw, dsys, drd, dwr, dprd, dpwr;
        unsigned us_p = 0, sy_p = 0, id_p = 0;

        if (maux_kstat_sys(&cur) < 0) {
            vs_flush();
            tf_puts(2, "vmstat: SYS_KSTAT unavailable (");
            tf_puts(2, strerror(errno));
            tf_puts(2, ")\n");
            return 1;
        }
        count_procs(&r, &b);

        if (have_prev) {
            dt = cur.ticks - prev.ticks;
            didle = cur.idle_ticks - prev.idle_ticks;
            dkern = cur.kern_ticks - prev.kern_ticks;
            dsw = cur.switches - prev.switches;
            dsys = cur.syscalls - prev.syscalls;
            drd = cur.mli_reads - prev.mli_reads;
            dwr = cur.mli_writes - prev.mli_writes;
            dprd = cur.pipe_reads - prev.pipe_reads;
            dpwr = cur.pipe_writes - prev.pipe_writes;
        } else {
            dt = cur.ticks;
            didle = cur.idle_ticks;
            dkern = cur.kern_ticks;
            dsw = cur.switches;
            dsys = cur.syscalls;
            drd = cur.mli_reads;
            dwr = cur.mli_writes;
            dprd = cur.pipe_reads;
            dpwr = cur.pipe_writes;
        }

        if (dt > 0) {
            unsigned long busy = (dt > didle) ? (dt - didle) : 0;
            unsigned long dus = (busy > dkern) ? (busy - dkern) : 0;
            us_p = vs_pct(dus, dt);
            sy_p = vs_pct(dkern, dt);
            id_p = vs_pct(didle, dt);
        }

        proc_tot = (cur.banks_total > cur.pool_total)
                       ? (unsigned)(cur.banks_total - cur.pool_total) : 0;
        proc_used = (proc_tot > (unsigned)cur.banks_free + (unsigned)cur.banks_lazy)
                        ? (proc_tot - cur.banks_free - cur.banks_lazy) : 0;

        vs_len = 0;
        vs_u(r, 2); vs_ch(' ');
        vs_u(b, 2); vs_ch(' ');
        vs_u((unsigned long)((unsigned)cur.banks_free << 6), 6); vs_ch(' ');
        vs_u((unsigned long)((unsigned)cur.banks_lazy << 6), 6); vs_ch(' ');
        vs_u((unsigned long)((unsigned)cur.pool_free << 6), 6); vs_ch(' ');
        vs_u((unsigned long)(proc_used << 6), 6); vs_ch(' ');
        vs_u(drd, 5); vs_ch(' ');
        vs_u(dwr, 4); vs_ch(' ');
        vs_u(dprd, 4); vs_ch(' ');
        vs_u(dpwr, 4); vs_ch(' ');
        vs_u(dt, 4); vs_ch(' ');
        vs_u(dsw, 5); vs_ch(' ');
        vs_u(dsys, 5); vs_ch(' ');
        vs_u(us_p, 2); vs_ch(' ');
        vs_u(sy_p, 2); vs_ch(' ');
        vs_u(id_p, 2); vs_ch('\n');
        vs_flush();

        prev = cur;
        have_prev = 1;
        ++iter;
        if (count > 0 && iter >= count)
            break;
        sleep(delay);
    }
    return 0;
}
