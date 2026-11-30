/* rgrep -- a small grep on the SDK's regex engine (sdk/maux/common/regex.c):
 *   rgrep [-E] [-i] [-v] [-c] [-n] [-q] pattern [file...]
 * Exit 0 if a line was selected, 1 if none, 2 on error (as POSIX grep).
 * Reads maux text (bit 7 set, $8D) and Unix text; lines up to 255 bytes
 * (longer lines are split). Unbuffered output through write(). */
#include <errno.h>
#include <fcntl.h>
#include <regex.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static regex_t re;
static char inv, count, num, quiet, multi;
static unsigned long matches;

static void out(const char *s, unsigned n)
{
    write(1, s, n);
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

static int scan(int fd, const char *name)
{
    static char in[256], line[256];
    unsigned len = 0;
    unsigned long lineno = 0, c = 0;
    int n, i;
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
            if ((regexec(&re, line, 0, 0, 0) == 0) != inv) {
                ++c;
                if (quiet)
                    return 1;
                if (!count) {
                    if (multi) {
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
        if (multi) {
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
    char msg[64];
    while ((c = getopt(argc, argv, "Eivcnq")) != -1)
        switch (c) {
        case 'E': flags |= REG_EXTENDED; break;
        case 'i': flags |= REG_ICASE; break;
        case 'v': inv = 1; break;
        case 'c': count = 1; break;
        case 'n': num = 1; break;
        case 'q': quiet = 1; break;
        default:
            fprintf(stderr, "usage: rgrep [-Eivcnq] pattern [file...]\n");
            return 2;
        }
    if (optind >= argc) {
        fprintf(stderr, "usage: rgrep [-Eivcnq] pattern [file...]\n");
        return 2;
    }
    if ((e = regcomp(&re, argv[optind++], flags)) != 0) {
        regerror(e, &re, msg, sizeof msg);
        fprintf(stderr, "rgrep: %s\n", msg);
        return 2;
    }
    multi = argc - optind > 1;
    if (optind == argc) {
        if (scan(0, "(standard input)") > 0)
            return 0;
    } else
        for (i = optind; i < argc; ++i) {
            if ((fd = open(argv[i], O_RDONLY)) < 0) {
                fprintf(stderr, "rgrep: %s: %s\n", argv[i], strerror(errno));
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
