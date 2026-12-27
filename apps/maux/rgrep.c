/* rgrep -- POSIX grep on the SDK's regex engine (sdk/maux/common/regex.c):
 *   rgrep [-E|-F] [-i] [-v] [-c] [-n] [-q] [-l] [-h|-H] [-e pat]... [-f file] [pattern] [file...]
 * Exit 0 if a line was selected, 1 if none, 2 on error (as POSIX grep).
 * Reads maux text (bit 7 set, $8D) and Unix text; lines up to 255 bytes
 * (longer lines are split). Unbuffered output through write(). */

#include "cli_help.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "color_gate.h"

#define MAX_PATS 16

static regex_t res[MAX_PATS];
/* A2-1787: literal-prefix prefilter per regex pattern.  pref_len[i]==0
 * means no usable prefix (match may occur without any literal text).
 * Otherwise every matching line must contain pref[i] as a substring
 * (pre-lowered when the pattern was compiled REG_ICASE). */
static char pref[MAX_PATS][24];
static unsigned pref_len[MAX_PATS];
static char *fixed_pats[MAX_PATS];
static unsigned fixed_lens[MAX_PATS];   /* A2-1766: cached strlen per fixed pattern */
static int npats = 0;
static char inv, count, num, quiet, fixed, icase, list_files, force_h, force_H, multi;
static int color_on;   /* A2-1470: resolved --color gate */
static unsigned long matches;

/* A2-1766: batched stdout.  Selected-line output used to issue up to
 * five write() calls per line (name, colon, number, line, newline);
 * segments now accumulate in a 512-byte buffer flushed by scan() at
 * every exit and whenever it fills.  errs() stays direct on fd 2. */
static char obuf[512];
static unsigned olen;

/* A2-3921 (P0-FS-THROUGHPUT-OPT slice 7): pattern loading and scanning never
 * overlap; one shared 2048 B static read buffer gives both the 2048 B chunks
 * (kernel read loop serves <=512 B XFER blocks internally, so one read()
 * amortizes over four) while keeping the soft stack unchanged and leaving
 * enough guest heap for regex compilation on current main (A2-1766). */
static char inbuf[2048];

static void oflush(void)
{
    if (olen) {
        if (write(1, obuf, olen) < 0) {}
        olen = 0;
    }
}

static void out(const char *s, unsigned n)
{
    while (n) {
        unsigned room = sizeof obuf - olen;
        unsigned take = n < room ? n : room;
        memcpy(obuf + olen, s, take);
        olen += take;
        s += take;
        n -= take;
        if (olen == sizeof obuf)
            oflush();
    }
}

static void errs(const char *s)
{
    if (write(2, s, (unsigned)strlen(s)) < 0) {}
}

/* A2-1766: two digits per /100 with a pair table (pattern #40 family)
 * instead of one unsigned-long %10//10 per digit. */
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

static void outnum(unsigned long v)
{
    char b[20];
    unsigned char i = 20;
    if (v == 0) {
        out("0", 1);
        return;
    }
    while (v >= 100UL) {
        unsigned long q = v / 100UL;
        unsigned r = (unsigned)(v - q * 100UL);
        b[--i] = dec2[r * 2 + 1];
        b[--i] = dec2[r * 2];
        v = q;
    }
    if (v >= 10UL) {
        unsigned r = (unsigned)v;
        b[--i] = dec2[r * 2 + 1];
        b[--i] = dec2[r * 2];
    } else {
        b[--i] = (char)('0' + (int)v);
    }
    out(b + i, 20 - i);
}

/* A2-1766: plen is the cached pattern length (was a strlen(pat) on
 * every line); in icase mode the stored pattern is pre-lowered at
 * add_pattern time, so the inner loop lowercases only the line side. */
static int fixed_match(const char *line, const char *pat, unsigned plen)
{
    const char *p;
    if (plen == 0)
        return 1;
    if (!icase)
        return strstr(line, pat) != NULL;
    for (p = line; *p; ++p) {
        unsigned j = 0;
        while (j < plen && p[j] &&
               tolower((unsigned char)p[j]) == (unsigned char)pat[j])
            ++j;
        if (j == plen)
            return 1;
    }
    return 0;
}

/* A2-1787: extract the guaranteed literal prefix of a regex: leading
 * literal chars (a leading '^' anchor is skipped) up to the first
 * metacharacter or optionally-quantified char ('*'/'?'/'{0' after a
 * char makes that char non-guaranteed, so stop before it).  Any match
 * of the pattern contains this prefix as a substring.
 * A2-2670: any '|' (ERE alternation or BRE "\|") means a match need not
 * contain the leading branch's text, so no prefix is guaranteed. */
static void build_prefix(int idx, const char *pat, int icase_pat)
{
    unsigned j = 0, k = 0;
    if (strchr(pat, '|')) {
        pref[idx][0] = 0;
        pref_len[idx] = 0;
        return;
    }
    if (pat[0] == '^')
        j = 1;
    while (pat[j] && k < sizeof pref[idx] - 1) {
        char c = pat[j], nc = pat[j + 1];
        if (c == '.' || c == '^' || c == '$' || c == '|' || c == '(' ||
            c == ')' || c == '[' || c == ']' || c == '{' || c == '}' ||
            c == '*' || c == '+' || c == '?' || c == '\\')
            break;
        if (nc == '*' || nc == '?')
            break;
        if (nc == '{') {
            if (pat[j + 2] == '0')
                break;
            pref[idx][k++] = icase_pat ? (char)tolower((unsigned char)c) : c;
            break;          /* repetition: stop after the repeated char */
        }
        pref[idx][k++] = icase_pat ? (char)tolower((unsigned char)c) : c;
        j += (nc == '+') ? 2 : 1;
    }
    pref[idx][k] = 0;
    pref_len[idx] = k;
}

/* necessary-condition test: 0 means the pattern cannot match line */
static int pref_ok(int i, const char *line)
{
    if (!pref_len[i])
        return 1;
    if (icase)
        return fixed_match(line, pref[i], pref_len[i]);
    return strstr(line, pref[i]) != NULL;
}

static int line_matches(const char *line)
{
    int i;
    for (i = 0; i < npats; ++i) {
        if (fixed) {
            if (fixed_match(line, fixed_pats[i], fixed_lens[i]))
                return 1;
        } else {
            if (pref_ok(i, line) && regexec(&res[i], line, 0, 0, 0) == 0)
                return 1;
        }
    }
    return 0;
}

static int add_pattern(const char *pat, int flags)
{
    int e;
    char msg[64];
    if (npats >= MAX_PATS) {
        errs("rgrep: too many patterns\n");
        return 2;
    }
    if (fixed) {
        size_t len = strlen(pat), k;
        char *cp = malloc(len + 1);
        if (!cp) {
            errs("rgrep: out of memory\n");
            return 2;
        }
        strcpy(cp, pat);
        if (icase)
            for (k = 0; k < len; ++k)
                cp[k] = (char)tolower((unsigned char)cp[k]);
        fixed_lens[npats] = (unsigned)len;
        fixed_pats[npats++] = cp;
        return 0;
    }
    if ((e = regcomp(&res[npats], pat, flags)) != 0) {
        regerror(e, &res[npats], msg, sizeof msg);
        errs("rgrep: ");
        errs(msg);
        errs("\n");
        return 2;
    }
    build_prefix(npats, pat, (flags & REG_ICASE) != 0);
    ++npats;
    return 0;
}

static int load_patfile(const char *path, int flags)
{
    static char line[128];
    int fd = open(path, O_RDONLY);
    unsigned len = 0;
    int n, i, r;
    if (fd < 0) {
        errs("rgrep: ");
        errs(path);
        errs(": ");
        errs(strerror(errno));
        errs("\n");
        return 2;
    }
    for (;;) {
        n = read(fd, inbuf, sizeof inbuf);
        if (n < 0) {
            close(fd);
            return 2;
        }
        for (i = 0; i <= n; ++i) {
            char ch;
            if (i == n) {
                if (n) break;
                if (!len) goto done;
                ch = '\n';
            } else {
                ch = inbuf[i] & 0x7F;
            }
            if (ch == '\r') ch = '\n';
            if (ch != '\n' && len < sizeof line - 1) {
                line[len++] = ch;
                continue;
            }
            line[len] = 0;
            r = add_pattern(line, flags);
            if (r) {
                close(fd);
                return r;
            }
            len = 0;
        }
        if (!n) break;
    }
done:
    close(fd);
    return 0;
}

/* A2-1470: emit a selected line, wrapping every match in bold red
 * SGR when color is on (GNU grep style). Matches are located with the
 * same engines line_matches uses; an empty match advances one byte so
 * the loop always terminates. */
static void out_match_at(const char *line, unsigned start, unsigned len)
{
    out(line + start, len);
}

static void out_colored(const char *line, unsigned len)
{
    unsigned pos = 0;
    int i;
    if (!color_on || inv) {
        out(line, len);
        return;
    }
    for (;;) {
        unsigned best_start = (unsigned)-1, best_len = 0;
        for (i = 0; i < npats; ++i) {
            if (fixed) {
                const char *pat = fixed_pats[i];
                unsigned plen = fixed_lens[i], j;
                for (j = pos; j + plen <= len; ++j) {
                    unsigned k = 0;
                    while (k < plen &&
                           (icase ? tolower((unsigned char)line[j + k]) ==
                                    (unsigned char)pat[k]
                                  : line[j + k] == pat[k]))
                        ++k;
                    if (k == plen) {
                        if (j < best_start) { best_start = j; best_len = plen; }
                        break;
                    }
                }
            } else {
                regmatch_t m;
                if (pref_ok(i, line) &&
                    regexec(&res[i], line + pos, 1, &m, 0) == 0 &&
                    m.rm_so >= 0 && (unsigned)m.rm_so + pos < best_start) {
                    best_start = pos + (unsigned)m.rm_so;
                    best_len = (unsigned)(m.rm_eo - m.rm_so);
                }
            }
        }
        if (best_start == (unsigned)-1)
            break;
        if (best_start > pos)
            out(line + pos, best_start - pos);
        out("\033[01;31m", 8);
        out_match_at(line, best_start, best_len);
        out("\033[0m", 4);
        pos = best_start + (best_len ? best_len : 1);
        if (pos > len)
            break;
    }
    if (pos < len)
        out(line + pos, len - pos);
}

static int scan(int fd, const char *name)
{
    static char line[256];
    unsigned len = 0;
    unsigned long lineno = 0, c = 0;
    int n, i;
    int show_name = force_H ? 1 : force_h ? 0 : multi;

    for (;;) {
        n = read(fd, inbuf, sizeof inbuf);
        if (n < 0) {
            oflush();
            return -1;
        }
        for (i = 0; i <= n; ++i) {
            char ch;
            if (i == n) {
                if (n)
                    break;
                if (!len)
                    goto done;
                ch = '\n';          /* last line without a newline */
            } else
                ch = inbuf[i] & 0x7F;
            if (ch == '\r')
                ch = '\n';
            if (ch != '\n' && len < sizeof line - 1) {
                line[len++] = ch;
                continue;
            }
            line[len] = 0;
            ++lineno;
            if (line_matches(line) != inv) {
                ++c;
                if (quiet) {
                    oflush();
                    return 1;
                }
                if (list_files) {
                    out(name, strlen(name));
                    out("\n", 1);
                    oflush();
                    matches += c;
                    return 0;
                }
                if (!count) {
                    if (show_name) {
                        out(name, strlen(name));
                        out(":", 1);
                    }
                    if (num) {
                        outnum(lineno);
                        out(":", 1);
                    }
                    out_colored(line, len);
                    out("\n", 1);
                }
            }
            len = 0;
        }
        if (!n)
            break;
    }
done:
    if (count) {
        if (show_name) {
            out(name, strlen(name));
            out(":", 1);
        }
        outnum(c);
        out("\n", 1);
    }
    oflush();
    matches += c;
    return 0;
}

int main(int argc, char *argv[])
{
    int c, flags = REG_NOSUB, e, i, fd, bad = 0;
    const char *epats[MAX_PATS];
    const char *fpats[4];
    int ne = 0, nf = 0, cmode = COLOR_AUTO, ci;
    if (cli_help(argc, argv, CLI_H_RESERVED_H)) {
        errs("usage: rgrep [--color[=auto|always|never]] [-EFivcnqlhH] [-e pat] [-f file] [pattern] [file...]\n");
        return 0;
    }

    /* A2-1470: pull --color[=...] out before getopt (the SDK getopt
     * has no long options). Removal shifts argv left in place. */
    for (ci = 1; ci < argc; ci++) {
        if (strcmp(argv[ci], "--") == 0)
            break;
        if (!strncmp(argv[ci], "--color", 7) &&
            (argv[ci][7] == '\0' || argv[ci][7] == '=')) {
            int m = color_gate_parse(argv[ci][7] == '=' ? argv[ci] + 8 : (char *)0);
            int k;
            if (m < 0) {
                errs("usage: rgrep [--color[=auto|always|never]] [-EFivcnqlhH] [-e pat] [-f file] [pattern] [file...]\n");
                return 2;
            }
            cmode = m;
            for (k = ci; k + 1 < argc; k++)
                argv[k] = argv[k + 1];
            argc--;
            ci--;
        }
    }
    color_on = color_gate_on(cmode, isatty(1), getenv("TERM"),
                             getenv("NO_COLOR") != (char *)0);
    if (color_on)
        flags &= ~REG_NOSUB;   /* need match spans for highlighting */

    while ((c = getopt(argc, argv, "EFivcnqlhHe:f:")) != -1)
        switch (c) {
        case 'E': flags |= REG_EXTENDED; fixed = 0; break;
        case 'F': fixed = 1; break;
        case 'i': flags |= REG_ICASE; icase = 1; break;
        case 'v': inv = 1; break;
        case 'c': count = 1; break;
        case 'n': num = 1; break;
        case 'q': quiet = 1; break;
        case 'l': list_files = 1; break;
        case 'h': force_h = 1; force_H = 0; break;
        case 'H': force_H = 1; force_h = 0; break;
        case 'e':
            if (ne < MAX_PATS) epats[ne++] = optarg;
            break;
        case 'f':
            if (nf < 4) fpats[nf++] = optarg;
            break;
        default:
            errs("usage: rgrep [-EFivcnqlhH] [-e pat] [-f file] [pattern] [file...]\n");
            return 2;
        }

    for (i = 0; i < ne; ++i)
        if (add_pattern(epats[i], flags))
            return 2;
    for (i = 0; i < nf; ++i)
        if (load_patfile(fpats[i], flags))
            return 2;

    if (ne == 0 && nf == 0) {
        if (optind >= argc) {
            errs("usage: rgrep [-EFivcnqlhH] [-e pat] [-f file] [pattern] [file...]\n");
            return 2;
        }
        if (add_pattern(argv[optind++], flags))
            return 2;
    }

    multi = argc - optind > 1;
    if (optind == argc) {
        if (scan(0, "(standard input)") > 0)
            return 0;
    } else
        for (i = optind; i < argc; ++i) {
            if (strcmp(argv[i], "-") == 0) {
                if (scan(0, "(standard input)") > 0)
                    return 0;
                continue;
            }
            if ((fd = open(argv[i], O_RDONLY)) < 0) {
                errs("rgrep: ");
                errs(argv[i]);
                errs(": ");
                errs(strerror(errno));
                errs("\n");
                bad = 1;
                continue;
            }
            e = scan(fd, argv[i]);
            close(fd);
            if (e > 0)
                return 0;
        }
    return bad ? 2 : matches ? 0 : 1;
}
