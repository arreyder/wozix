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

/* A2-1696: one batched output buffer for the whole run.  seq used to emit a
 * putchar() per character; with the 64-byte maux stdio buffer that is one
 * maux write() per line.  Buffering here removes the per-character stdio
 * call and cuts the guest syscalls by the buffer ratio. */
static char obuf[512];
static unsigned olen;
static int oerr;

static void oflush(void)
{
    if (olen) {
        if (write(1, obuf, olen) != (int)olen)
            oerr = 1;
        olen = 0;
    }
}

static void och(int c)
{
    if (olen == sizeof obuf)
        oflush();
    obuf[olen++] = (char)c;
}

static void oputs(const char *s)
{
    while (*s)
        och((unsigned char)*s++);
}

/* A2-1696: decimal pairs "00".."99" (pattern #29 family).  Two digits per
 * 100-division -- one division and two table loads for a pair -- replaces
 * one division per digit; the a2emu65 digit microbenchmark measured 4.2x
 * (1,295 -> 312 cycles per 1..100 value). */
static const char dec2[201] =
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

/* digits least significant first into d; returns the count */
static int udigits(char *d, unsigned long v)
{
    int n = 0;
    if (v <= 0xFFFFUL) {
        unsigned u = (unsigned)v;
        while (u >= 100u) {
            unsigned q = u / 100u;
            unsigned r = u - q * 100u;
            d[n++] = dec2[r * 2 + 1];
            d[n++] = dec2[r * 2];
            u = q;
        }
        if (u >= 10u) {
            d[n++] = dec2[(unsigned)u * 2 + 1];
            d[n++] = dec2[(unsigned)u * 2];
        } else {
            d[n++] = (char)('0' + (int)u);
        }
        return n;
    }
    while (v >= 100UL) {
        unsigned long q = v / 100UL;
        unsigned r = (unsigned)(v - q * 100UL);
        d[n++] = dec2[r * 2 + 1];
        d[n++] = dec2[r * 2];
        v = q;
    }
    if (v >= 10UL) {
        unsigned r = (unsigned)v;
        d[n++] = dec2[r * 2 + 1];
        d[n++] = dec2[r * 2];
    } else {
        d[n++] = (char)('0' + (int)v);
    }
    return n;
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
    if (u <= 0xFFFFUL) {
        unsigned t = (unsigned)u;
        if (t >= 10000u) return w + 5;
        if (t >= 1000u) return w + 4;
        if (t >= 100u) return w + 3;
        if (t >= 10u) return w + 2;
        return w + 1;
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
    unsigned long u;
    int neg = 0, len, pad;

    if (v < 0) {
        neg = 1;
        u = (unsigned long)(-(v + 1)) + 1UL;
    } else {
        u = (unsigned long)v;
    }
    len = udigits(buf, u);

    pad = width - len - neg;
    if (neg)
        och('-');
    while (pad-- > 0)
        och('0');
    while (len > 0)
        och(buf[--len]);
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

    /* A2-1763: incr==1 over non-negative values -- maintain the decimal
     * digits (least significant first) and increment with carry between
     * numbers instead of a fresh pair-table division per number.  The
     * emitted bytes are identical to print_padded(cur, w) for every cur
     * in [first,last]; all other shapes keep the general path below. */
    if (incr == 1 && first >= 0 && last >= first) {
        char dig[20];
        int ndig = udigits(dig, (unsigned long)first);
        int single_nl = (sep[0] == '\n' && sep[1] == '\0');
        int seplen = single_nl ? 1 : (int)strlen(sep);
        cur = first;
        for (;;) {
            int len = ndig, pad = (equal_width ? w : ndig) - len;
            int i = len, need = len + (pad > 0 ? pad : 0) + seplen + 1;
            /* direct stores into obuf: one capacity check per number
             * instead of one per character (A2-1763) */
            if (need <= (int)sizeof obuf) {
                if (olen + (unsigned)need > sizeof obuf)
                    oflush();
                while (pad-- > 0)
                    obuf[olen++] = '0';
                while (i > 0)
                    obuf[olen++] = dig[--i];
            } else {
                while (pad-- > 0)
                    och('0');
                while (i > 0)
                    och(dig[--i]);
            }
            if (cur == last) {
                och('\n');
                oflush();
                return oerr ? 1 : 0;
            }
            if (single_nl)
                och('\n');
            else
                oputs(sep);
            ++cur;
            i = 0;
            while (i < ndig && dig[i] == '9') {
                dig[i++] = '0';
            }
            if (i < ndig) {
                dig[i]++;
            } else {
                dig[i++] = '1';
                ndig = i;
            }
        }
    }

    /* A2-1779: incr==-1 -- borrow-decrement the magnitude downward over
     * non-negative values, or grow the magnitude downward over
     * non-positive values (sign per value).  Same maintained-digit
     * discipline as the incr==1 path above (kept separate so its hot
     * loop pays no sign/index overhead); bytes identical to
     * print_padded(cur, w) throughout. */
    if (incr == -1 && ((first >= 0 && last >= 0) ||
                       (first <= 0 && last <= first))) {
        char dig[20];
        unsigned long mag0 = first < 0 ? 0UL - (unsigned long)first
                                       : (unsigned long)first;
        int ndig = udigits(dig, mag0);
        int single_nl = (sep[0] == '\n' && sep[1] == '\0');
        int seplen = single_nl ? 1 : (int)strlen(sep);
        int down_nonneg = first >= 0;
        cur = first;
        for (;;) {
            int sign = cur < 0;
            int len = ndig + sign, pad = (equal_width ? w : len) - len;
            int i = ndig, need = len + (pad > 0 ? pad : 0) + seplen + 1;
            if (need <= (int)sizeof obuf) {
                if (olen + (unsigned)need > sizeof obuf)
                    oflush();
                if (sign)
                    obuf[olen++] = '-';
                while (pad-- > 0)
                    obuf[olen++] = '0';
                while (i > 0)
                    obuf[olen++] = dig[--i];
            } else {
                if (sign)
                    och('-');
                while (pad-- > 0)
                    och('0');
                while (i > 0)
                    och(dig[--i]);
            }
            if (cur == last) {
                och('\n');
                oflush();
                return oerr ? 1 : 0;
            }
            if (single_nl)
                och('\n');
            else
                oputs(sep);
            --cur;
            i = 0;
            if (down_nonneg) {
                while (dig[i] == '0') {
                    dig[i++] = '9';
                }
                dig[i]--;
                while (ndig > 1 && dig[ndig - 1] == '0')
                    --ndig;
            } else {
                while (i < ndig && dig[i] == '9') {
                    dig[i++] = '0';
                }
                if (i < ndig) {
                    dig[i]++;
                } else {
                    dig[i++] = '1';
                    ndig = i;
                }
            }
        }
    }

    cur = first;
    for (;;) {
        if (equal_width)
            print_padded(cur, w);
        else
            print_padded(cur, 0);

        if ((incr > 0 && (last < LONG_MIN + incr || cur > last - incr)) ||
            (incr < 0 && (last > LONG_MAX + incr || cur < last - incr)))
            break;
        oputs(sep);
        cur += incr;
    }
    och('\n');
    oflush();
    return oerr ? 1 : 0;

badnum:
    fputs("seq: invalid integer argument\n", stderr);
    return 1;
}
