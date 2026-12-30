/* lsblk -- what volumes the maux block devices carry (A2-648).
 *
 *   lsblk            probe /dev/sNdM for N=1..7, M=1..2
 *   lsblk <path>     classify one file or device
 *
 * SYS_DEVLIST enumerates the kernel's synthetic devices. Probing reads the
 * first three blocks through the regular /dev/sNdM interface. */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "lsblk_core.h"

#define PROBE_MAX (3 * 512)

/* A2-1783: one buffered line + one write() per report (was a printf
 * per device with per-field ministdio flushes).  %-14s left-justified
 * name, pair-table block count. */
static const char lb_dec2[201] =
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
static char lb_buf[160];
static unsigned lb_len;

static void lb_ch(char c)
{
    if (lb_len == sizeof lb_buf) {
        if (write(1, lb_buf, lb_len) < 0) {}
        lb_len = 0;
    }
    lb_buf[lb_len++] = c;
}

static void lb_str(const char *s)
{
    while (*s)
        lb_ch(*s++);
}

/* The old printf("%-14s ...") format's width is ignored by ministdio
 * (verified byte-for-byte: no padding is emitted), so the name is
 * followed by exactly the format's single space in every line. */
static void lb_name14(const char *s)
{
    lb_str(s);
}

static void lb_u(unsigned long v)
{
    char d[20];
    int nd = 0;
    if (v == 0) {
        d[nd++] = '0';
    } else {
        while (v >= 100UL) {
            unsigned long q = v / 100UL;
            unsigned r = (unsigned)(v - q * 100UL);
            d[nd++] = lb_dec2[r * 2 + 1];
            d[nd++] = lb_dec2[r * 2];
            v = q;
        }
        if (v >= 10UL) {
            unsigned r = (unsigned)v;
            d[nd++] = lb_dec2[r * 2 + 1];
            d[nd++] = lb_dec2[r * 2];
        } else {
            d[nd++] = (char)('0' + (int)v);
        }
    }
    while (nd > 0)
        lb_ch(d[--nd]);
}

static void lb_flush(void)
{
    if (lb_len) {
        if (write(1, lb_buf, lb_len) < 0) {}
        lb_len = 0;
    }
}

static void report(const char *what, const uint8_t *b, int n)
{
    struct lsblk_info info;
    char size[24];

    lb_len = 0;
    if (n < 1026) {
        lb_name14(what);
        lb_str(" unreadable (");
        lb_str(n < 0 ? strerror(errno) : "short read");
        lb_str(")\n");
        lb_flush();
        return;
    }
    if (!lsblk_classify(b, (unsigned)n, &info)) {
        lb_name14(what);
        lb_str(" unknown format (");
        lb_u((unsigned long)n);
        lb_str(" bytes readable)\n");
        lb_flush();
        return;
    }
    lsblk_size(size, sizeof size, info.blocks);
    lb_name14(what);
    lb_ch(' ');
    lb_str(info.kind == LSBK_MINIX ? "Minix v2" : "ProDOS");
    lb_str("  ");
    lb_str(info.name[0] ? info.name : "(no label)");
    lb_str("  ");
    lb_str(size);
    lb_str("  ");
    lb_u((unsigned long)info.blocks);
    lb_str(" blocks (512 B)\n");
    lb_flush();
}

static int probe_one(const char *path)
{
    uint8_t b[PROBE_MAX];
    int fd = open(path, O_RDONLY), n = -1;

    if (fd >= 0) {
        int saved;
        n = (int)read(fd, b, sizeof b);
        saved = errno;
        close(fd);
        errno = saved;
    }
    report(path, b, n);
    return fd >= 0 && n > 0;
}

int main(int argc, char *argv[])
{
    int found = 0;

    if (argc == 2)
        return probe_one(argv[1]) ? 0 : 1;
    if (argc > 2) {
        fputs("usage: lsblk [path]\n", stderr);
        return 2;
    }
    {
        unsigned char units[16];
        int i, n = maux_devlist(units, sizeof units);
        if (n < 0) {
            perror("lsblk");
            return 1;
        }
        for (i = 0; i < n; ++i) {
            char path[] = "/dev/s0d1";
            if (!(units[i] & 0x70))
                continue;
            path[6] += (units[i] >> 4) & 7;
            path[8] += units[i] >> 7;
            if (probe_one(path))
                ++found;
        }
    }
    return found > 0 ? 0 : 1;
}
