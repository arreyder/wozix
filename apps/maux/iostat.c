/* iostat -- report measured CPU, ProDOS MLI I/O, pipe I/O, and block devices
 *   iostat [delay [count]]
 * All counters are measured directly from SYS_KSTAT (patch 0008) and
 * SYS_DEVLIST (stock maux 1.0).
 *
 * A2-1831: the numeric fields of the four per-iteration rows are built in a
 * 512 B buffer with a pair-table decimal formatter and emitted with one
 * fwrite() per row, replacing the per-field printf() calls (the printf
 * engine was ~80% of the tool's cycles: vfprintf + per-char print/putc +
 * the %lu __udivsi3/__mulsi3 pairs).  The all-string header row and the two
 * `%-12s` name prefixes are formatted once at startup with snprintf() and
 * replayed with fwrite(), so the bytes stay exactly what the platform
 * printf produces -- the LLVM-MOS printf drops the width of a left-justified
 * %s while glibc pads it, and the base build shows the same split.  The
 * host differential pins new == base on the host; the bench pins new ==
 * base on the 65C02.
 */
#include <errno.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------- buffered output -- */

static char obuf[512];
static unsigned olen;

/* platform-printf bytes for the constant string fields (see header) */
static char hdr[64], pmli[16], pipe_[16];
static unsigned hdr_len, pmli_len, pipe_len;

static unsigned fmt_len(int r, unsigned cap)
{
    if (r < 0)
        return 0;
    return (unsigned)r < cap ? (unsigned)r : cap - 1;
}

static void oflush(void)
{
    if (olen) {
        (void)fwrite(obuf, 1, olen, stdout);
        olen = 0;
    }
}

static void och(char c)
{
    if (olen == sizeof obuf)
        oflush();
    obuf[olen++] = c;
}

static void ostr(const char *s)
{
    while (*s)
        och(*s++);
}

static void omem(const char *p, unsigned n)
{
    while (n) {
        unsigned room = sizeof obuf - olen;
        unsigned take = n < room ? n : room;
        memcpy(obuf + olen, p, take);
        olen += take;
        p += take;
        n -= take;
        if (olen == sizeof obuf)
            oflush();
    }
}

static void ospaces(unsigned n)
{
    while (n--)
        och(' ');
}

/* two decimal digits per /100 division (A2-1696 pattern #40) */
static const char digits100[201] =
    "00010203040506070809" "10111213141516171819"
    "20212223242526272829" "30313233343536373839"
    "40414243444546474849" "50515253545556575859"
    "60616263646566676869" "70717273747576777879"
    "80818283848586878889" "90919293949596979899";

/* right-aligned (or left-aligned) unsigned decimal, no printf */
static void ou(unsigned long v, unsigned width, int left)
{
    char d[24];
    unsigned n = 0, pad;
    while (v >= 100) {
        unsigned r = (unsigned)(v % 100);
        v /= 100;
        d[n++] = digits100[2 * r + 1];
        d[n++] = digits100[2 * r];
    }
    if (v >= 10) {
        d[n++] = digits100[2 * (unsigned)v + 1];
        d[n++] = digits100[2 * (unsigned)v];
    } else {
        d[n++] = (char)('0' + (unsigned)v);
    }
    pad = width > n ? width - n : 0;
    if (!left)
        ospaces(pad);
    while (n)
        och(d[--n]);
    if (left)
        ospaces(pad);
}

int main(int argc, char *argv[])
{
    unsigned delay = 0, count = 1, iter = 0;
    struct maux_kstat_sys prev, cur;
    int have_prev = 0, ndev, i;
    unsigned char devs[16];

    if (argc >= 2) {
        delay = (unsigned)atoi(argv[1]);
        if (delay == 0) delay = 1;
        count = (argc >= 3) ? (unsigned)atoi(argv[2]) : 0;
    }

    hdr_len = fmt_len(snprintf(hdr, sizeof hdr,
                               "%-12s %8s %8s %8s %8s  %s\n",
                               "Subsystem", "reads", "writes", "ops/s",
                               "active", "notes"), sizeof hdr);
    pmli_len = fmt_len(snprintf(pmli, sizeof pmli, "%-12s ", "prodos-mli"),
                       sizeof pmli);
    pipe_len = fmt_len(snprintf(pipe_, sizeof pipe_, "%-12s ", "ipc-pipe"),
                       sizeof pipe_);

    ndev = maux_devlist(devs, sizeof devs);
    printf("Wozix 65C02  (ProDOS block devices:");
    if (ndev > 0) {
        for (i = 0; i < ndev; ++i) {
            unsigned slot = (devs[i] >> 4) & 7;
            unsigned drv = ((devs[i] >> 7) & 1) + 1;
            printf(" /dev/s%ud%u", slot, drv);
        }
    } else {
        fputs(" none", stdout);
    }
    puts(")\n");

    for (;;) {
        unsigned long dt, didle, dkern, drd, dwr, dprd, dpwr;
        unsigned long secs;
        unsigned us_p = 0, sy_p = 0, id_p = 0;

        if (maux_kstat_sys(&cur) < 0) {
            fprintf(stderr, "iostat: SYS_KSTAT unavailable (%s)\n", strerror(errno));
            return 1;
        }
        if (have_prev) {
            dt = cur.ticks - prev.ticks;
            didle = cur.idle_ticks - prev.idle_ticks;
            dkern = cur.kern_ticks - prev.kern_ticks;
            drd = cur.mli_reads - prev.mli_reads;
            dwr = cur.mli_writes - prev.mli_writes;
            dprd = cur.pipe_reads - prev.pipe_reads;
            dpwr = cur.pipe_writes - prev.pipe_writes;
        } else {
            dt = cur.ticks;
            didle = cur.idle_ticks;
            dkern = cur.kern_ticks;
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
        secs = dt / 60UL;
        if (secs == 0) secs = 1;

        olen = 0;
        ostr("avg-cpu(meas):  %user ");
        ou(us_p, 3, 0);
        ostr("   %sys ");
        ou(sy_p, 3, 0);
        ostr("   %idle ");
        ou(id_p, 3, 0);
        ostr("  (");
        ou(dt, 0, 0);
        ostr(" ticks)\n");
        omem(hdr, hdr_len);
        omem(pmli, pmli_len);
        ou(drd, 8, 0);
        och(' ');
        ou(dwr, 8, 0);
        och(' ');
        ou((drd + dwr) / secs, 8, 0);
        och(' ');
        ou((unsigned)cur.oft_used, 4, 0);
        och('/');
        ou((unsigned)cur.oft_max, 3, 1);
        ostr("  ProDOS MLI file I/O\n");
        omem(pipe_, pipe_len);
        ou(dprd, 8, 0);
        och(' ');
        ou(dpwr, 8, 0);
        och(' ');
        ou((dprd + dpwr) / secs, 8, 0);
        och(' ');
        ou((unsigned)cur.pipes_used, 4, 0);
        och('/');
        ou((unsigned)cur.pipes_max, 3, 1);
        ostr("  kernel ring pipes\n\n");
        oflush();
        fflush(stdout);

        prev = cur;
        have_prev = 1;
        ++iter;
        if (count > 0 && iter >= count)
            break;
        sleep(delay);
    }
    return 0;
}
