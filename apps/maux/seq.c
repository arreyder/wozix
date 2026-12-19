/* seq -- print a sequence of integers
 *   seq [-w] [-s sep] LAST
 *   seq [-w] [-s sep] FIRST LAST
 *   seq [-w] [-s sep] FIRST INCREMENT LAST
 */

#include "cli_help.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int parse_long(const char *s, long *out)
{
    char *end;
    long v;
    if (!s || !*s)
        return -1;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno || *end != '\0')
        return -1;
    *out = v;
    return 0;
}

static int num_width(long v)
{
    int w = 0;
    unsigned long u;
    if (v < 0) {
        w = 1;
        u = (unsigned long)(-(v + 1)) + 1UL;
    } else {
        u = (unsigned long)v;
    }
    do {
        ++w;
        u /= 10;
    } while (u);
    return w;
}

static void print_padded(long v, int width)
{
    char buf[16];
    int len = 0;
    unsigned long u;
    int neg = 0, pad;

    if (v < 0) {
        neg = 1;
        u = (unsigned long)(-(v + 1)) + 1UL;
    } else {
        u = (unsigned long)v;
    }
    do {
        buf[len++] = (char)('0' + (u % 10));
        u /= 10;
    } while (u);

    pad = width - len - neg;
    if (neg)
        putchar('-');
    while (pad-- > 0)
        putchar('0');
    while (len > 0)
        putchar(buf[--len]);
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs("usage: seq [-w] [-s sep] [first [incr]] last\n", stderr);
        return 0;
    }
    const char *sep = "\n";
    int equal_width = 0;
    long first = 1, incr = 1, last = 1;
    long cur;
    int i = 1, npos, w = 0;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        /* Negative numbers start with '-' followed by a digit */
        if (argv[i][1] >= '0' && argv[i][1] <= '9')
            break;
        if (strcmp(argv[i], "-w") == 0) {
            equal_width = 1;
            ++i;
        } else if (strcmp(argv[i], "-s") == 0) {
            if (i + 1 >= argc) {
                fputs("seq: option requires an argument -- s\n", stderr);
                return 1;
            }
            sep = argv[i + 1];
            i += 2;
        } else if (strncmp(argv[i], "-s", 2) == 0) {
            sep = argv[i] + 2;
            ++i;
        } else {
            fputs("usage: seq [-w] [-s sep] [first [incr]] last\n", stderr);
            return 1;
        }
    }

    npos = argc - i;
    if (npos < 1 || npos > 3) {
        fputs("usage: seq [-w] [-s sep] [first [incr]] last\n", stderr);
        return 1;
    }
    if (npos == 1) {
        if (parse_long(argv[i], &last) < 0)
            goto badnum;
    } else if (npos == 2) {
        if (parse_long(argv[i], &first) < 0 || parse_long(argv[i + 1], &last) < 0)
            goto badnum;
    } else {
        if (parse_long(argv[i], &first) < 0 ||
            parse_long(argv[i + 1], &incr) < 0 ||
            parse_long(argv[i + 2], &last) < 0)
            goto badnum;
    }
    if (incr == 0) {
        fputs("seq: zero increment\n", stderr);
        return 1;
    }

    if (equal_width) {
        int wf = num_width(first);
        int wl;
        long endv = first;
        if ((incr > 0 && first <= last) || (incr < 0 && first >= last)) {
            /* exact modulo-2^N arithmetic: |last-first| can exceed
               LONG_MAX, so reduce in unsigned (wrap is defined) and
               convert back; endv provably lands in [first,last]. */
            unsigned long ud = (unsigned long)last - (unsigned long)first;
            unsigned long un = (unsigned long)incr;
            unsigned long steps;
            if (incr < 0) {
                ud = 0UL - ud;
                un = (unsigned long)(-(incr + 1)) + 1UL;
            }
            steps = ud / un;
            endv = (long)((unsigned long)first + steps * (unsigned long)incr);
        }
        wl = num_width(endv);
        w = wf > wl ? wf : wl;
    }

    if ((incr > 0 && first > last) || (incr < 0 && first < last))
        return 0;

    cur = first;
    for (;;) {
        if (equal_width)
            print_padded(cur, w);
        else
            print_padded(cur, 0);

        if ((incr > 0 && (last < LONG_MIN + incr || cur > last - incr)) ||
            (incr < 0 && (last > LONG_MAX + incr || cur < last - incr)))
            break;
        fputs(sep, stdout);
        cur += incr;
    }
    putchar('\n');
    return ferror(stdout) ? 1 : 0;

badnum:
    fputs("seq: invalid integer argument\n", stderr);
    return 1;
}
