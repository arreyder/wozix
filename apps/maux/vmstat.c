/* vmstat -- report RamWorks memory, IPC, I/O, scheduler, and CPU statistics
 *   vmstat [delay [count]]
 * First line shows cumulative counts since boot; subsequent lines show
 * interval deltas measured via SYS_KSTAT (patch 0008). */
#include <errno.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
static char vs_buf[160];
static unsigned vs_len;

static void vs_ch(char c)
{
    vs_buf[vs_len++] = c;
}

/* unsigned long right-aligned in width (space padded), printf %<w>lu */
static void vs_u(unsigned long v, int width)
{
    char d[20];
    int nd = 0, pad;
    if (v == 0) {
        d[nd++] = '0';
    } else {
        while (v >= 100UL) {
            unsigned long q = v / 100UL;
            unsigned r = (unsigned)(v - q * 100UL);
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

int main(int argc, char *argv[])
{
    unsigned delay = 0, count = 1, iter = 0;
    struct maux_kstat_sys prev, cur;
    int have_prev = 0;

    if (argc >= 2) {
        delay = (unsigned)atoi(argv[1]);
        if (delay == 0) delay = 1;
        count = (argc >= 3) ? (unsigned)atoi(argv[2]) : 0;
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
            fprintf(stderr, "vmstat: SYS_KSTAT unavailable (%s)\n", strerror(errno));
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
            us_p = (unsigned)((dus * 100UL) / dt);
            sy_p = (unsigned)((dkern * 100UL) / dt);
            id_p = (unsigned)((didle * 100UL) / dt);
        }

        proc_tot = (cur.banks_total > cur.pool_total)
                       ? (unsigned)(cur.banks_total - cur.pool_total) : 0;
        proc_used = (proc_tot > (unsigned)cur.banks_free + (unsigned)cur.banks_lazy)
                        ? (proc_tot - cur.banks_free - cur.banks_lazy) : 0;

        vs_len = 0;
        vs_u(r, 2); vs_ch(' ');
        vs_u(b, 2); vs_ch(' ');
        vs_u((unsigned long)cur.banks_free * 64UL, 6); vs_ch(' ');
        vs_u((unsigned long)cur.banks_lazy * 64UL, 6); vs_ch(' ');
        vs_u((unsigned long)cur.pool_free * 64UL, 6); vs_ch(' ');
        vs_u((unsigned long)proc_used * 64UL, 6); vs_ch(' ');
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
