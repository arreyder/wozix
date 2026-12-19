/* A2-1930 host test: ministdio.c stdout write(1) count + byte identity.
 *
 * Built by scripts/test-a21930-sdk-io.sh: ministdio.c is compiled with
 * -I sdk/maux/llvm-mos/test/hostinc (ms_-prefixed stdio shadow) and
 * -Dwrite=t_write, so every write(1) lands in the recorder below.
 * LLVM-MOS printf emits through putc() one char at a time, so feeding the
 * formatted text through ms_putc is the same path a printf line takes.
 *
 * Usage: ministdio_host_test [--expect-writes N]
 */
#include <stdio.h>      /* the hostinc shadow: ms_* names */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int snprintf(char *, size_t, const char *, ...);

static unsigned char got[8192];
static unsigned got_len;
static int writes1, maxw;

long t_write(int fd, const void *buf, unsigned long n)
{
    if (fd == 1) {
        writes1++;
        if ((int)n > maxw)
            maxw = (int)n;
        memcpy(got + got_len, buf, n);
        got_len += (unsigned)n;
    }
    return (long)n;
}

int main(int argc, char **argv)
{
    static char want[8192];
    unsigned want_len = 0;
    int expect = -1, line, k;
    char tmp[160];

    if (argc == 3 && !strcmp(argv[1], "--expect-writes"))
        expect = atoi(argv[2]);

    /* 24 ls -l style lines of 79 chars + '\n' (a full 80-col screen). */
    for (line = 0; line < 24; line++) {
        int n = snprintf(tmp, sizeof tmp,
                         "-rwxr-xr-x 1 root wheel %6d Dec 18 23:%02d file%02d.bin  ", 1000 + line, line, line);
        while (n < 79)
            tmp[n++] = '.';
        tmp[n++] = '\n';
        for (k = 0; k < n; k++)
            putc(tmp[k], stdout);
        memcpy(want + want_len, tmp, (size_t)n);
        want_len += (unsigned)n;
    }
    /* One unterminated tail flushed by fflush (the exit-destructor path). */
    for (k = 0; k < 5; k++)
        putc("tail!"[k], stdout);
    fflush(stdout);
    memcpy(want + want_len, "tail!", 5);
    want_len += 5;

    {
        int same = got_len == want_len && !memcmp(got, want, want_len);
        char msg[200];
        int n = snprintf(msg, sizeof msg,
                         "write(1) calls=%d max_chunk=%d bytes=%u identical=%s\n",
                         writes1, maxw, got_len, same ? "yes" : "NO");
        (void)!write(2, msg, (size_t)n);
        if (!same)
            return 1;
        if (expect >= 0 && writes1 != expect) {
            (void)!write(2, "FAIL: write count != --expect-writes\n", 37);
            return 1;
        }
    }
    return 0;
}
