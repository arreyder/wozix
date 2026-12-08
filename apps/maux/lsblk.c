/* lsblk -- what volumes the maux block devices carry (A2-648).
 *
 *   lsblk            probe /dev/sNdM for N=1..7, M=1..2
 *   lsblk <path>     classify one file or device
 *
 * The probe is an ordinary userland read of the first 2 KiB of each maux block
 * device (SYS_OPEN/READ on /dev/sNdM, the A2-311 interface). There is no
 * kernel-private call and no privilege beyond reading the device; a slot with
 * no card, or a device whose first blocks cannot be read, reports "unreadable"
 * rather than guessing. 0 kernel bytes. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "lsblk_core.h"

#define PROBE_MAX (2048 + 64)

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
    printf("%-14s %s  %s  %s  %u blocks (512 B)\n", what,
           info.kind == LSBK_MINIX ? "Minix v2" : "ProDOS",
           info.name[0] ? info.name : "(no label)",
           lsblk_size(size, sizeof size, info.blocks), (unsigned)info.blocks);
}

static int probe_one(const char *path)
{
    uint8_t b[PROBE_MAX];
    int fd = open(path, O_RDONLY), n = -1;

    errno = 0;
    if (fd >= 0) {
        n = (int)read(fd, b, sizeof b);
        close(fd);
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
        unsigned slot, drv;
        for (slot = 1; slot <= 7; ++slot) {
            for (drv = 1; drv <= 2; ++drv) {
                char path[32];
                snprintf(path, sizeof path, "/dev/s%ud%u", slot, drv);
                if (access(path, F_OK) != 0)
                    continue;
                if (probe_one(path))
                    ++found;
            }
        }
    }
    return found > 0 ? 0 : 1;
}
