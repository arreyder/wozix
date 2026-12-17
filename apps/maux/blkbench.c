/* blkbench -- sequential file write/read throughput (A2-653).
 *
 *   blkbench [-s <kb>] [-b <bs>] <path>
 *
 *   -s kb   transfer size in KiB (default 16, cap 16384)
 *   -b bs   block size per write/read in bytes (default 512, cap 4096)
 *
 * Writes then reads one temporary file beside the given path and reports both
 * rates, so the same command compares ProDOS, /mnt/MINIX and a FujiNet volume
 * on-device. It creates exactly one file -- <path>.blkbench.tmp, with
 * O_CREAT|O_EXCL so a pre-existing file is refused, never truncated -- and
 * removes it on every exit path, including the failure paths below.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blkbench_core.h"

#define BB_TMP_SUFFIX ".blkbench.tmp"

static unsigned long ticks(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) == 0 ? t.ticks : 0;
}

static void usage(void)
{
    fputs("usage: blkbench [-s <kb>] [-b <bs>] <path>\n", stderr);
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    static unsigned char buf[BB_MAX_BS];
    static char tmp[128];
    unsigned long kb = BB_DEF_KB, bs = BB_DEF_BS, total, done, t0, t1, wt, rt;
    const char *path = 0;
    char line[80];
    int fd, i;
    ssize_t n;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            if (!bb_parse_u32(argv[++i], &kb) || kb < 1 || kb > BB_MAX_KB) {
                usage();
                return 2;
            }
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            if (!bb_parse_u32(argv[++i], &bs) || bs < 1 || bs > BB_MAX_BS) {
                usage();
                return 2;
            }
        } else if (argv[i][0] == '-') {
            usage();
            return 2;
        } else if (!path) {
            path = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    if (!path || !*path) {
        usage();
        return 2;
    }
    if (strlen(path) + sizeof BB_TMP_SUFFIX > sizeof tmp) {
        fputs("blkbench: path too long\n", stderr);
        return 2;
    }
    strcpy(tmp, path);
    strcat(tmp, BB_TMP_SUFFIX);
    total = kb * 1024UL;

    for (i = 0; i < (int)bs; i++)
        buf[i] = (unsigned char)(0x5A ^ (i & 0xFF));

    fd = bb_open_tmp(tmp);
    if (fd < 0) {
        if (errno == EEXIST)
            fprintf(stderr, "blkbench: refusing to overwrite existing %s\n", tmp);
        else
            fprintf(stderr, "blkbench: cannot create %s: %s\n", tmp, strerror(errno));
        return 1;
    }
    t0 = ticks();
    for (done = 0; done < total; done += (unsigned long)n) {
        unsigned long left = total - done;
        unsigned long chunk = left < bs ? left : bs;
        n = write(fd, buf, (int)chunk);
        if (n <= 0) {
            fprintf(stderr, "blkbench: write failed at %lu: %s\n", done, strerror(errno));
            close(fd);
            unlink(tmp);
            return 1;
        }
    }
    t1 = ticks();
    close(fd);
    wt = t1 - t0;

    fd = open(tmp, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "blkbench: cannot reopen %s: %s\n", tmp, strerror(errno));
        unlink(tmp);
        return 1;
    }
    t0 = ticks();
    done = 0;
    while ((n = read(fd, buf, (int)bs)) > 0)
        done += (unsigned long)n;
    t1 = ticks();
    close(fd);
    rt = t1 - t0;
    unlink(tmp);

    if (done != total) {
        fprintf(stderr, "blkbench: short read (%lu of %lu bytes)\n", done, total);
        return 1;
    }

    printf("BLKBENCH %s %lu KiB in %lu-byte blocks\n", path, kb, bs);
    bb_fmt_rate(total, wt, line, sizeof line);
    printf("  write %s\n", line);
    bb_fmt_rate(total, rt, line, sizeof line);
    printf("  read  %s\n", line);
    bb_fmt_secs(wt, line, sizeof line);
    printf("  write time %s\n", line);
    bb_fmt_secs(rt, line, sizeof line);
    printf("  read time  %s\n", line);
    return 0;
}
