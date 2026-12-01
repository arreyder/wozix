/* rgrep -- POSIX grep on the SDK's regex engine (sdk/maux/common/regex.c):
 *   rgrep [-E|-F] [-i] [-v] [-c] [-n] [-q] [-l] [-h|-H] [-e pat]... [-f file] [pattern] [file...]
 * Exit 0 if a line was selected, 1 if none, 2 on error (as POSIX grep).
 * Reads maux text (bit 7 set, $8D) and Unix text; lines up to 255 bytes
 * (longer lines are split). Unbuffered output through write(). */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_PATS 16

static regex_t res[MAX_PATS];
static char *fixed_pats[MAX_PATS];
static int npats = 0;
static char inv, count, num, quiet, fixed, icase, list_files, force_h, force_H, multi;
static unsigned long matches;

static void out(const char *s, unsigned n)
{
    if (write(1, s, n) < 0) {}
}

static void errs(const char *s)
{
    if (write(2, s, (unsigned)strlen(s)) < 0) {}
}

static void outnum(unsigned long v)
{
    char b[11];
    unsigned char i = 10;
    do {
        b[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    out(b + i, 10 - i);
}

static int fixed_match(const char *line, const char *pat)
{
    size_t plen = strlen(pat);
    const char *p;
    if (plen == 0)
        return 1;
    if (!icase)
        return strstr(line, pat) != NULL;
    for (p = line; *p; ++p) {
        size_t j = 0;
        while (j < plen && p[j] &&
               tolower((unsigned char)p[j]) == tolower((unsigned char)pat[j]))
            ++j;
        if (j == plen)
            return 1;
    }
    return 0;
}

static int line_matches(const char *line)
{
    int i;
    for (i = 0; i < npats; ++i) {
        if (fixed) {
            if (fixed_match(line, fixed_pats[i]))
                return 1;
        } else {
            if (regexec(&res[i], line, 0, 0, 0) == 0)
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
        char *cp = malloc(strlen(pat) + 1);
        if (!cp) {
            errs("rgrep: out of memory\n");
            return 2;
        }
        strcpy(cp, pat);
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
    ++npats;
    return 0;
}

static int load_patfile(const char *path, int flags)
{
    static char in[128], line[128];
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
        n = read(fd, in, sizeof in);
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
                ch = in[i] & 0x7F;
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

static int scan(int fd, const char *name)
{
    static char in[256], line[256];
    unsigned len = 0;
    unsigned long lineno = 0, c = 0;
    int n, i;
    int show_name = force_H ? 1 : force_h ? 0 : multi;

    for (;;) {
        n = read(fd, in, sizeof in);
        if (n < 0)
            return -1;
        for (i = 0; i <= n; ++i) {
            char ch;
            if (i == n) {
                if (n)
                    break;
                if (!len)
                    goto done;
                ch = '\n';          /* last line without a newline */
            } else
                ch = in[i] & 0x7F;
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
                if (quiet)
                    return 1;
                if (list_files) {
                    out(name, strlen(name));
                    out("\n", 1);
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
                    out(line, len);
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
    matches += c;
    return 0;
}

int main(int argc, char *argv[])
{
    int c, flags = REG_NOSUB, e, i, fd, bad = 0;
    const char *epats[MAX_PATS];
    const char *fpats[4];
    int ne = 0, nf = 0;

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
