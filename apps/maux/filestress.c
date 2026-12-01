/* filestress: concurrent open-file integrity under ProDOS I/O-buffer lending
 * (docs/integration/kernel-memory.md).
 *
 *   filestress N KB    N files (<= 5: fds 3-7) of KB kilobytes each;
 *                      names carry the pid, so instances can run at once
 *
 * Phase 1 opens all N files at once and writes them round-robin in
 * chunks of different sizes, so more files are open than the kernel has
 * resident MLI buffers and lending must park and restore. Phase 2 reopens
 * all N at once and reads them round-robin, checking every byte against
 * a per-file pattern. Phase 3 removes them. Prints "FILESTRESS OK" or the
 * first mismatch; times are 60 Hz kernel ticks. */
#include <fcntl.h>
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned long ticks(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) == 0 ? t.ticks : 0;
}

static unsigned char pat(unsigned f, unsigned long i)
{
    return (unsigned char)(i * (f + 3) + (i >> 8) + f * 17);
}

static unsigned char buf[200];

int main(int argc, char **argv)
{
    unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 8, f;
    unsigned long kb = argc > 2 ? strtoul(argv[2], 0, 10) : 2, size, pos[12];
    int fd[12];
    char name[12][16];
    unsigned long t0, t1, t2;
    int done;
    if (n < 1 || n > 12) n = 8;
    size = kb * 1024UL;
    for (f = 0; f < n; ++f) {
        sprintf(name[f], "/tmp/f%u.%u", (unsigned)getpid() & 0xFF, f);
        unlink(name[f]);
        fd[f] = open(name[f], O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd[f] < 0) { printf("FILESTRESS FAIL open-w %u (%u open)\n", f, f); return 1; }
        pos[f] = 0;
    }
    t0 = ticks();
    do {
        done = 1;
        for (f = 0; f < n; ++f) {
            unsigned chunk = 37 + 23 * f, i;
            unsigned long left = size - pos[f];
            if (!left) continue;
            done = 0;
            if (chunk > left) chunk = (unsigned)left;
            for (i = 0; i < chunk; ++i) buf[i] = pat(f, pos[f] + i);
            if (write(fd[f], buf, chunk) != (int)chunk) { printf("FILESTRESS FAIL write %u at %lu\n", f, pos[f]); return 1; }
            pos[f] += chunk;
        }
    } while (!done);
    for (f = 0; f < n; ++f) close(fd[f]);
    t1 = ticks();
    for (f = 0; f < n; ++f) {
        fd[f] = open(name[f], O_RDONLY);
        if (fd[f] < 0) { printf("FILESTRESS FAIL open-r %u\n", f); return 1; }
        pos[f] = 0;
    }
    do {
        done = 1;
        for (f = 0; f < n; ++f) {
            unsigned chunk = 41 + 19 * f, i;
            unsigned long left = size - pos[f];
            int r;
            if (!left) continue;
            done = 0;
            if (chunk > left) chunk = (unsigned)left;
            r = read(fd[f], buf, chunk);
            if (r != (int)chunk) { printf("FILESTRESS FAIL read %u at %lu got %d\n", f, pos[f], r); return 1; }
            for (i = 0; i < chunk; ++i)
                if (buf[i] != pat(f, pos[f] + i)) { printf("FILESTRESS FAIL data file %u byte %lu\n", f, pos[f] + i); return 1; }
            pos[f] += chunk;
        }
    } while (!done);
    if (read(fd[0], buf, 1) != 0) { printf("FILESTRESS FAIL eof\n"); return 1; }
    for (f = 0; f < n; ++f) { close(fd[f]); unlink(name[f]); }
    t2 = ticks();
    printf("FILESTRESS OK files=%u kb=%lu write_ticks=%lu read_ticks=%lu\n", n, kb, t1 - t0, t2 - t1);
    return 0;
}
