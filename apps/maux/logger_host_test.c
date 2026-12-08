/* Host test for apps/maux/logfmt.h (the shared logger/dmesg core).
 *
 * Compiled with the system headers, it exercises the exact RFC 3164 PRI
 * encoding, tag/message formatting, stdin-style line logging, 8 KiB-style
 * rotation, and the dmesg -n / -c tail/clear logic that ships on the 6502.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -o /tmp/logger_host \
 *       apps/maux/logger_host_test.c && /tmp/logger_host
 */
#define _XOPEN_SOURCE 700 /* mkdtemp under -std=c99 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "logfmt.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

static long fsize(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 ? (long)st.st_size : -1;
}

static char *slurp(const char *p)
{
    static char buf[8192];
    FILE *f = fopen(p, "r");
    size_t n;
    if (!f)
        return NULL;
    n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

int main(void)
{
    char dir[] = "/tmp/logfmt-test-XXXXXX";
    char out[128], in[64];
    char log[256], bak[260], rd[256], rdout[260];
    int pri;

    check(lf_parse_pri("user.notice", &pri) == 0 && pri == 13, "PRI user.notice=13");
    check(lf_parse_pri("kern.info", &pri) == 0 && pri == 6, "PRI kern.info=6");
    check(lf_parse_pri("daemon.err", &pri) == 0 && pri == 27, "PRI daemon.err=27");
    check(lf_parse_pri("user", &pri) == 0 && pri == 13, "PRI bare facility=13 (notice)");
    check(lf_parse_pri("13", &pri) == 0 && pri == 13, "PRI numeric 13");
    check(lf_parse_pri("bogus", &pri) != 0, "PRI bogus rejected");
    check(lf_parse_pri("user.bogus", &pri) != 0, "PRI bad severity rejected");

    check(lf_format_line(out, sizeof out, 13, "boot", "hello") > 0 &&
              strcmp(out, "<13>apple2e boot: hello\n") == 0,
          "RFC 3164 format line");

    if (!mkdtemp(dir)) {
        printf("FAIL: mkdtemp\n");
        return 2;
    }
    snprintf(log, sizeof log, "%s/messages", dir);
    snprintf(bak, sizeof bak, "%s/messages.1", dir);
    snprintf(rd, sizeof rd, "%s/dmesg", dir);
    snprintf(rdout, sizeof rdout, "%s/out", dir);

    /* Rotation: cap 40 B; line "<13>apple2e t: a\n" is 18 B, so the 3rd write
     * (18+18+18=54 > 40) rotates messages -> messages.1 first. */
    lf_log_line(log, 40, 13, "t", "a", 0);
    lf_log_line(log, 40, 13, "t", "b", 0);
    lf_log_line(log, 40, 13, "t", "c", 0);
    /* each line is 17 B, so at max=40 the 3rd write (51 > 40) rotates first */
    check(strstr(slurp(bak), "<13>apple2e t: a\n") != NULL &&
              strstr(slurp(bak), "<13>apple2e t: b\n") != NULL,
          "rotation moved the two prior lines to messages.1");
    check(fsize(log) == 17 && strcmp(slurp(log), "<13>apple2e t: c\n") == 0,
          "post-rotation messages holds only the new line");

    /* Second rotation must overwrite messages.1 cleanly (ProDOS MLI_RENAME
     * returns EEXIST when the target already exists, so a remove must precede
     * it). "d" -> 34 B (no rotate), "e" -> 51 B > 40 (rotate again). */
    lf_log_line(log, 40, 13, "t", "d", 0);
    lf_log_line(log, 40, 13, "t", "e", 0);
    check(strstr(slurp(bak), "<13>apple2e t: c\n") != NULL &&
              strstr(slurp(bak), "<13>apple2e t: d\n") != NULL &&
              strstr(slurp(bak), "<13>apple2e t: a\n") == NULL,
          "second rotation overwrites messages.1 (no stale lines)");
    check(strcmp(slurp(log), "<13>apple2e t: e\n") == 0,
          "post-second-rotation messages holds only the new line");

    /* stdin-style line logging through lf_log_stream. */
    snprintf(in, sizeof in, "%s/stdin.txt", dir);
    {
        FILE *w = fopen(in, "w");
        fputs("line one\r\nline two\n", w);
        fclose(w);
    }
    {
        FILE *r = fopen(in, "r");
        lf_log_stream(r, log, 0, 14, "pipe", 0);
        fclose(r);
    }
    check(strstr(slurp(log), "<14>apple2e pipe: line one\n") != NULL &&
              strstr(slurp(log), "<14>apple2e pipe: line two\n") != NULL,
          "lf_log_stream logged both stdin lines (CR stripped)");

    /* dmesg: build 3 lines, tail last 2 (-n 2), then tail all + clear (-c). */
    {
        FILE *w = fopen(rd, "w");
        fputs("boot 1\nboot 2\nboot 3\n", w);
        fclose(w);
    }
    {
        FILE *o = fopen(rdout, "w");
        lf_tail(rd, 2, 0, o);
        fclose(o);
    }
    check(strcmp(slurp(rdout), "boot 2\nboot 3\n") == 0, "dmesg -n 2 prints last 2 lines");
    check(fsize(rd) == 21, "dmesg (no -c) leaves the file intact");
    {
        FILE *o = fopen(rdout, "w");
        lf_tail(rd, 0, 1, o);
        fclose(o);
    }
    check(strcmp(slurp(rdout), "boot 1\nboot 2\nboot 3\n") == 0, "dmesg prints all with no -n");
    check(fsize(rd) == 0, "dmesg -c truncates the file after printing");

    printf("logger_host_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
