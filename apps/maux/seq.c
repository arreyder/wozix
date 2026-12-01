/* seq -- print a sequence of integers
 *   seq [-w] [-s sep] LAST
 *   seq [-w] [-s sep] FIRST LAST
 *   seq [-w] [-s sep] FIRST INCREMENT LAST
 */
#include <errno.h>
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
                fprintf(stderr, "seq: option requires an argument -- s\n");
                return 1;
            }
            sep = argv[i + 1];
            i += 2;
        } else if (strncmp(argv[i], "-s", 2) == 0) {
            sep = argv[i] + 2;
            ++i;
        } else {
            fprintf(stderr, "usage: seq [-w] [-s sep] [first [incr]] last\n");
            return 1;
        }
    }

    npos = argc - i;
    if (npos < 1 || npos > 3) {
        fprintf(stderr, "usage: seq [-w] [-s sep] [first [incr]] last\n");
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
        fprintf(stderr, "seq: zero increment\n");
        return 1;
    }

    if (equal_width) {
        int wf = num_width(first);
        int wl;
        long endv = first;
        if ((incr > 0 && first <= last) || (incr < 0 && first >= last)) {
            long steps = (last - first) / incr;
            endv = first + steps * incr;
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
            printf("%ld", cur);

        if ((incr > 0 && cur > last - incr) ||
            (incr < 0 && cur < last - incr))
            break;
        fputs(sep, stdout);
        cur += incr;
    }
    putchar('\n');
    return ferror(stdout) ? 1 : 0;

badnum:
    fprintf(stderr, "seq: invalid integer argument\n");
    return 1;
}
