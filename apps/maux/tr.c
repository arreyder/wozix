/* tr -- translate, delete or squeeze bytes.
 *   tr [-cCds] set1 [set2]
 *   tr [-cCdst] set1 set2
 *
 * A2-1757: native byte-oriented implementation.  Set parsing builds 256-byte
 * delete / translate / squeeze tables once; the stream loop is one table
 * lookup per input byte over chunked read()/write(), with no per-rune stdio
 * and no per-byte set scan.
 */

#include "cli_help.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A2-1816: the expansion lists keep duplicates (pairing is positional and a
 * repeated string1 character keeps its last pairing, as GNU does); a plain
 * 256-entry cap truncated long class/repeat expansions. */
#define SETMAX 1024

struct set {
    unsigned char v[SETMAX];   /* expansion, in order */
    unsigned char has[256];
    unsigned n;
};

static int cflag, dflag, sflag, tflag;

static const char usage_text[] =
    "usage: tr [-cCds] set1 [set2]\n"
    "  -c, -C, --complement         use the complement of set1\n"
    "  -d, --delete                 delete characters in set1\n"
    "  -s, --squeeze-repeats        replace runs of set1 (or set2) char\n"
    "  -t, --truncate-set1          truncate set1 to the length of set2\n";

/* ---------------------------------------------------------------- sets -- */

static int is_alpha(unsigned c) { return (c | 0x20) >= 'a' && (c | 0x20) <= 'z'; }
static int is_digit(unsigned c) { return c >= '0' && c <= '9'; }

static int class_test(const char *name, unsigned n, unsigned c)
{
    switch (n) {
    case 5:
        if (!memcmp(name, "alnum", 5)) return is_alpha(c) || is_digit(c);
        if (!memcmp(name, "alpha", 5)) return is_alpha(c);
        if (!memcmp(name, "blank", 5)) return c == ' ' || c == '\t';
        if (!memcmp(name, "cntrl", 5)) return c < 0x20 || c == 0x7F;
        if (!memcmp(name, "digit", 5)) return is_digit(c);
        if (!memcmp(name, "graph", 5)) return c > 0x20 && c < 0x7F;
        if (!memcmp(name, "lower", 5)) return c >= 'a' && c <= 'z';
        if (!memcmp(name, "print", 5)) return c >= 0x20 && c < 0x7F;
        if (!memcmp(name, "punct", 5))
            return c > 0x20 && c < 0x7F && !is_alpha(c) && !is_digit(c);
        if (!memcmp(name, "space", 5))
            return c == ' ' || (c >= '\t' && c <= '\r');
        if (!memcmp(name, "upper", 5)) return c >= 'A' && c <= 'Z';
        break;
    case 6:
        if (!memcmp(name, "xdigit", 6))
            return is_digit(c) || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f');
        break;
    }
    return -1;   /* unknown class */
}

static void set_add(struct set *s, unsigned char c)
{
    s->has[c] = 1;
    if (s->n < SETMAX)
        s->v[s->n++] = c;
}

/* one character of a set string, escapes resolved; returns bytes consumed */
static int set_char(const char *p, unsigned char *out)
{
    if (p[0] != '\\' || p[1] == '\0') {
        *out = (unsigned char)p[0];
        return 1;
    }
    switch (p[1]) {
    case 'a': *out = '\a'; return 2;
    case 'b': *out = '\b'; return 2;
    case 'f': *out = '\f'; return 2;
    case 'n': *out = '\n'; return 2;
    case 'r': *out = '\r'; return 2;
    case 't': *out = '\t'; return 2;
    case 'v': *out = '\v'; return 2;
    case '\\': *out = '\\'; return 2;
    default:
        if (p[1] >= '0' && p[1] <= '7') {
            unsigned v = 0;
            int i = 1;
            while (i < 4 && p[i] >= '0' && p[i] <= '7')
                v = v * 8 + (unsigned)(p[i++] - '0');
            *out = (unsigned char)v;
            return i;
        }
        *out = (unsigned char)p[1];   /* GNU: unrecognized escape is literal */
        return 2;
    }
}

static void parse_set(const char *str, struct set *s, unsigned set1len,
                      int is_set1)
{
    const char *p = str;

    while (*p) {
        if (p[0] == '[' && (p[1] == ':' || p[1] == '=')) {
            /* [:class:] / [=c=] */
            char kind = p[1];
            const char *e = strchr(p + 2, kind);
            if (e && e[1] == ']') {
                if (kind == '=') {
                    if (e - (p + 2) != 1)
                        goto literal;
                    set_add(s, (unsigned char)p[2]);
                } else {
                    unsigned i;
                    int hit;
                    if (e == p + 2) {
                        fprintf(stderr, "tr: invalid character class\n");
                        exit(1);
                    }
                    for (i = 0; i < 256; i++) {
                        hit = class_test(p + 2, (unsigned)(e - p - 2), i);
                        if (hit < 0) {
                            fprintf(stderr, "tr: invalid character class\n");
                            exit(1);
                        }
                        if (hit)
                            set_add(s, (unsigned char)i);
                    }
                }
                p = e + 2;
                continue;
            }
        }
        if (p[0] == '[' && p[1] != '\0') {
            unsigned char c;
            int used = set_char(p + 1, &c);
            const char *r = p + 1 + used;
            if (r[0] == '*') {
                unsigned long count;
                const char *d = r + 1;
                if (*d == ']') {
                    /* A2-1816: GNU rejects the unbounded form in string1 */
                    if (is_set1) {
                        fprintf(stderr, "tr: the [c*] repeat construct may "
                                        "not appear in string1\n");
                        exit(1);
                    }
                    count = set1len > s->n ? set1len - s->n : 0;
                    if (count > SETMAX)
                        count = SETMAX;
                    while (count--)
                        set_add(s, c);
                    p = d + 1;
                    continue;
                }
                count = 0;
                while (*d >= '0' && *d <= '9')
                    count = count * 10 + (unsigned long)(*d++ - '0');
                if (*d == ']') {
                    if (count > SETMAX)   /* bounded: v[] cannot hold more */
                        count = SETMAX;
                    while (count--)
                        set_add(s, c);
                    p = d + 1;
                    continue;
                }
            }
        }
literal:
        {
            unsigned char c;
            int used = set_char(p, &c);
            /* RANGE a-z; a trailing '-' is a literal */
            if (p[used] == '-' && p[used + 1] != '\0') {
                unsigned char end;
                int used2 = set_char(p + used + 1, &end);
                if (end < c) {
                    fprintf(stderr, "tr: range-endpoints of '%c-%c' are in "
                                    "reverse collating sequence order\n", c, end);
                    exit(1);
                }
                for (; c <= end; c++)
                    set_add(s, c);
                p += used + 1 + used2;
                continue;
            }
            set_add(s, c);
            p += used;
        }
    }
}

/* ---------------------------------------------------------------- main -- */

static unsigned char del_tab[256];
static unsigned char sqz_tab[256];
static unsigned char map_tab[256];
static unsigned char ibuf[1024];
static unsigned char obuf[1024];

static unsigned olen;

static void oflush(void)
{
    unsigned off = 0;
    while (off < olen) {
        ssize_t w = write(1, obuf + off, olen - off);
        if (w <= 0) {
            perror("tr: write");
            exit(1);
        }
        off += (unsigned)w;
    }
    olen = 0;
}

static void och(unsigned char c)
{
    if (olen == sizeof obuf)
        oflush();
    obuf[olen++] = c;
}

/* A2-1831: bulk write for the fused translate fast path (same partial-write
 * loop as oflush, but from the caller's buffer). */
static void owrite(const unsigned char *p, unsigned n)
{
    unsigned off = 0;
    while (off < n) {
        ssize_t w = write(1, p + off, n - off);
        if (w <= 0) {
            perror("tr: write");
            exit(1);
        }
        off += (unsigned)w;
    }
}

int main(int argc, char *argv[])
{
    struct set s1, s2;
    unsigned i, n;
    int nset = 0;
    const char *sets[2] = { NULL, NULL };

    /* a fresh invocation: the entry point is re-entered by the cycle bench */
    cflag = dflag = sflag = tflag = 0;
    memset(del_tab, 0, sizeof del_tab);
    memset(sqz_tab, 0, sizeof sqz_tab);
    olen = 0;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs(usage_text, stdout);
        return 0;
    }

    for (i = 1; i < (unsigned)argc; i++) {
        char *a = argv[i];
        if (a[0] == '-' && a[1] != '\0') {
            char *p;
            if (!strcmp(a, "--")) {
                i++;
                break;
            }
            if (!strcmp(a, "--complement")) { cflag = 1; continue; }
            if (!strcmp(a, "--delete")) { dflag = 1; continue; }
            if (!strcmp(a, "--squeeze-repeats")) { sflag = 1; continue; }
            if (!strcmp(a, "--truncate-set1")) { tflag = 1; continue; }
            for (p = a + 1; *p; p++) {
                switch (*p) {
                case 'c':
                case 'C': cflag = 1; break;
                case 'd': dflag = 1; break;
                case 's': sflag = 1; break;
                case 't': tflag = 1; break;
                default:
                    fprintf(stderr, "tr: invalid option -- %c\n", *p);
                    fputs(usage_text, stderr);
                    return 1;
                }
            }
            continue;
        }
        break;
    }

    for (; i < (unsigned)argc; i++) {
        if (nset == 2) {
            fprintf(stderr, "tr: extra operand '%s'\n", argv[i]);
            return 1;
        }
        sets[nset++] = argv[i];
    }

    if (nset == 0 || (dflag && sflag && nset != 2) ||
        (dflag && !sflag && nset != 1) ||
        (!dflag && !sflag && nset != 2) ||
        (!dflag && sflag && nset > 2)) {
        fputs(usage_text, stderr);
        return 1;
    }

    memset(&s1, 0, sizeof s1);
    memset(&s2, 0, sizeof s2);
    parse_set(sets[0], &s1, 0, 1);
    if (sets[1])
        parse_set(sets[1], &s2, s1.n, 0);

    if (sets[1] && s2.n == 0 && !tflag) {
        fprintf(stderr, "tr: when not truncating set1, string2 must be non-empty\n");
        return 1;
    }

    for (i = 0; i < 256; i++)
        map_tab[i] = (unsigned char)i;

    /* A2-1816: string1 pairs with string2 in *expansion order*, not byte
     * order, and a repeated character keeps its last pairing (GNU).  The
     * complement is still scanned in ascending order. */
    if (cflag) {
        n = 0;
        for (i = 0; i < 256; i++) {
            if (s1.has[i])
                continue;
            if (dflag)
                del_tab[i] = 1;
            n++;
            if (sets[1] && s2.n) {
                if (n <= s2.n)
                    map_tab[i] = s2.v[n - 1];
                else if (!tflag)
                    map_tab[i] = s2.v[s2.n - 1];
                /* -t: set1 beyond set2 keeps identity */
            }
        }
    } else {
        unsigned long k;
        for (k = 0; k < s1.n; k++) {
            i = s1.v[k];
            if (dflag) {
                del_tab[i] = 1;
                continue;
            }
            if (sets[1] && s2.n) {
                if (k < s2.n)
                    map_tab[i] = s2.v[k];
                else if (!tflag)
                    map_tab[i] = s2.v[s2.n - 1];
                /* -t: set1 beyond set2 keeps identity */
            }
        }
    }

    if (sflag) {
        if (sets[1]) {
            for (i = 0; i < 256; i++)
                sqz_tab[i] = s2.has[i];
        } else {
            for (i = 0; i < 256; i++)
                sqz_tab[i] = cflag ? !s1.has[i] : s1.has[i];
        }
    }

    {
        int have_last = 0;
        unsigned char last = 0;
        ssize_t rd;
        while ((rd = read(0, ibuf, sizeof ibuf)) > 0) {
            ssize_t k;
            /* A2-1831: fused decode+translate fast path for the common
             * `tr SET1 SET2` form (no -d/-s): one pass over the chunk with
             * no per-byte flag tests and one bulk write, instead of the
             * decode pass + the general per-byte loop through och(). */
            if (sets[1] && !dflag && !sflag) {
                for (k = 0; k < rd; k++) {
                    unsigned char c = (unsigned char)(ibuf[k] & 0x7F);
                    ibuf[k] = map_tab[c == '\r' ? '\n' : c];
                }
                owrite(ibuf, (unsigned)rd);
                continue;
            }
            /* A2-1816: decode maux text on raw reads (bit 7 set, 0x8D/0x0D
             * -> LF), exactly as rw.c does for fds 0-2 (A2-1782). */
            for (k = 0; k < rd; k++) {
                unsigned char d = (unsigned char)(ibuf[k] & 0x7F);
                ibuf[k] = (unsigned char)(d == '\r' ? '\n' : d);
            }
            for (k = 0; k < rd; k++) {
                unsigned char c = ibuf[k];
                if (dflag) {
                    if (del_tab[c])
                        continue;
                    if (sflag && sqz_tab[c] && have_last && last == c)
                        continue;
                    have_last = 1;
                    last = c;
                    och(c);
                    continue;
                }
                if (sets[1]) {
                    unsigned char m = map_tab[c];
                    if (sflag && sqz_tab[m] && have_last && last == m)
                        continue;
                    have_last = 1;
                    last = m;
                    och(m);
                } else {
                    if (sflag && sqz_tab[c] && have_last && last == c)
                        continue;
                    have_last = 1;
                    last = c;
                    och(c);
                }
            }
        }
        if (rd < 0) {
            perror("tr: read");
            return 1;
        }
    }
    oflush();
    return 0;
}
