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

static void report(const char *what, const uint8_t *b, int n)
{
    struct lsblk_info info;
    char size[24];

    if (n < 1026) {
        printf("%-14s unreadable (%s)\n", what, n < 0 ? strerror(errno) : "short read");
        return;
    }
    if (!lsblk_classify(b, (unsigned)n, &info)) {
        printf("%-14s unknown format (%d bytes readable)\n", what, n);
        return;
    }
    lsblk_size(size, sizeof size, info.blocks);
    printf("%-14s %s  %s  %s  %lu blocks (512 B)\n", what,
           info.kind == LSBK_MINIX ? "Minix v2" : "ProDOS",
           info.name[0] ? info.name : "(no label)",
           size, (unsigned long)info.blocks);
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
