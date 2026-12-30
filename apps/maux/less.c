/* less -- interactive pager for Apple IIe 80-col console and VT100 remote tty
 *   less [-N] [-e] [file]
 * Keys:
 *   Space / f / Ctrl-F : next page
 *   b / Ctrl-B         : previous page
 *   Enter / j / Ctrl-N : down one line
 *   k / Ctrl-P         : up one line
 *   g / G              : first / last page
 *   /pattern           : forward regex search (using SDK <regex.h>)
 *   n                  : repeat last search
 *   q                  : quit
 * When stdout is not a tty (e.g. piped), passes input straight through. */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "tui_diff.h"

static char *buf = NULL;
static size_t blen = 0, bcap = 0;
static size_t *lines = NULL;
static size_t nlines = 0, lcap = 0;
static int show_nums = 0;
static int quit_eof = 0;

static int slurp_input(int fd)
{
    char tmp[256];
    int n, i;
    size_t pos;

    for (;;) {
        n = read(fd, tmp, sizeof tmp);
        if (n < 0)
            return -1;
        if (n == 0)
            break;
        if (blen + (size_t)n + 1 > bcap) {
            size_t nc = bcap ? bcap * 2 : 1024;
            char *nb;
            while (nc < blen + (size_t)n + 1)
                nc += 1024;
            nb = realloc(buf, nc);
            if (!nb)
                return -1;
            buf = nb;
            bcap = nc;
        }
        for (i = 0; i < n; ++i) {
            char c = tmp[i] & 0x7F;
            if (c == '\r')
                c = '\n';
            buf[blen++] = c;
        }
    }
    if (!buf) {
        buf = malloc(1);
        if (!buf) return -1;
    }
    buf[blen] = '\0';

    pos = 0;
    while (pos < blen) {
        if (nlines + 1 > lcap) {
            size_t nc = lcap ? lcap * 2 : 128;
            size_t *nl = realloc(lines, nc * sizeof(size_t));
            if (!nl) return -1;
            lines = nl;
            lcap = nc;
        }
        lines[nlines++] = pos;
        while (pos < blen && buf[pos] != '\n')
            ++pos;
        if (pos < blen)
            buf[pos++] = '\0';
    }
    return 0;
}

/* Build one screen row (without newline) into out[cap]. Returns length. */
static int build_row(size_t top, int r, int cols, char *out, int cap)
{
    size_t idx = top + (size_t)r;
    int pos = 0;

    if (idx < nlines) {
        const char *s = buf + lines[idx];
        int maxc = cols - 1;
        int w = 0;
        if (show_nums) {
            int n = snprintf(out, (size_t)cap, "%4lu ", (unsigned long)(idx + 1));
            if (n > 0)
                pos = n < cap ? n : cap - 1;
            maxc -= 5;
        }
        while (s[w] && w < maxc && pos + 1 < cap)
            out[pos++] = s[w++];
    } else {
        if (cap > 1)
            out[pos++] = '~';
    }
    out[pos] = '\0';
    return pos;
}

static void draw_page(size_t top, int rows, int cols, const char *name, const char *msg)
{
    int r, w, maxc;
    size_t idx;
    /* A2-1082 dirty-row path, only inside the proven 80x24-class envelope:
     * rows<=24 and cols<=80 (the cache contract). Wider/taller terminals
     * keep the exact old full-repaint stream. */
    if (rows >= 4 && rows <= TUI_DIFF_MAXROWS && cols >= 20 && cols <= TUI_DIFF_MAXCOLS) {
        static tui_diff_t diff;
        static char page[TUI_DIFF_MAXROWS][TUI_DIFF_MAXCOLS + 1];
        static int drawn_rows = -1, drawn_cols = -1, drawn_nums = -1;
        unsigned char flags[TUI_DIFF_MAXROWS];
        int total = rows, changed = 0;

        for (r = 0; r < rows - 1; ++r)
            build_row(top, r, cols, page[r], (int)sizeof page[r]);
        if (msg && *msg) {
            snprintf(page[rows - 1], sizeof page[rows - 1], ":%s", msg);
        } else if (top + (size_t)(rows - 1) >= nlines) {
            snprintf(page[rows - 1], sizeof page[rows - 1], "%s (END)", name);
        } else {
            snprintf(page[rows - 1], sizeof page[rows - 1],
                     "%s lines %lu-%lu/%lu", name,
                     (unsigned long)(top + 1),
                     (unsigned long)(top + (size_t)(rows - 1)),
                     (unsigned long)nlines);
        }

        if (drawn_rows == rows && drawn_cols == cols && drawn_nums == show_nums) {
            tui_diff_begin(&diff, 0, 0);
            for (r = 0; r < total; ++r) {
                flags[r] = (unsigned char)tui_diff_take(&diff, r, page[r]);
                changed += flags[r];
            }
            (void)tui_diff_end(&diff, total);
            if (changed * 4 <= total * 3) {
                for (r = 0; r < total; ++r) {
                    if (!flags[r])
                        continue;
                    printf("\033[%d;1H%s\033[K", r + 1, page[r]);
                }
                fflush(stdout);
                return;
            }
            /* Near-total churn (page jump): fall through to full repaint. */
        } else {
            tui_diff_reset(&diff);
            tui_diff_begin(&diff, 0, 0);
            for (r = 0; r < total; ++r)
                (void)tui_diff_take(&diff, r, page[r]);
            (void)tui_diff_end(&diff, total);
            drawn_rows = rows;
            drawn_cols = cols;
            drawn_nums = show_nums;
        }
    }
    /* Emit clear/home on ANSI or simple separator */
    fputs("\033[2J\033[H", stdout);
    for (r = 0; r < rows - 1; ++r) {
        idx = top + (size_t)r;
        if (idx < nlines) {
            const char *s = buf + lines[idx];
            maxc = cols - 1;
            if (show_nums) {
                printf("%4lu ", (unsigned long)(idx + 1));
                maxc -= 5;
            }
            for (w = 0; s[w] && w < maxc; ++w)
                putchar(s[w]);
        } else {
            putchar('~');
        }
        putchar('\n');
    }
    if (msg && *msg) {
        printf(":%s", msg);
    } else if (top + (size_t)(rows - 1) >= nlines) {
        printf("%s (END)", name);
    } else {
        printf("%s lines %lu-%lu/%lu",
               name,
               (unsigned long)(top + 1),
               (unsigned long)(top + (size_t)(rows - 1)),
               (unsigned long)nlines);
    }
    fflush(stdout);
}

static int search_from(const char *pat, size_t start, size_t *found)
{
    regex_t re;
    size_t i;
    if (regcomp(&re, pat, REG_NOSUB) != 0)
        return -1;
    for (i = start; i < nlines; ++i) {
        if (regexec(&re, buf + lines[i], 0, NULL, 0) == 0) {
            regfree(&re);
            *found = i;
            return 1;
        }
    }
    regfree(&re);
    return 0;
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: less [-N] [-e] [file]\n");
        return 0;
    }
    int c, fd = 0, ttyfd = 0;
    const char *name = "(stdin)";
    struct winsize ws;
    struct termios orig, raw;
    int rows = 24, cols = 80;
    size_t top = 0, page;
    char pat[64] = "";
    char msg[64] = "";
    int have_tty_saved = 0;

    while ((c = getopt(argc, argv, "Ne")) != -1) {
        switch (c) {
        case 'N': show_nums = 1; break;
        case 'e': quit_eof = 1; break;
        default:
            fprintf(stderr, "usage: less [-N] [-e] [file]\n");
            return 1;
        }
    }
    if (optind < argc && strcmp(argv[optind], "-") != 0) {
        name = argv[optind];
        fd = open(name, O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "less: %s: %s\n", name, strerror(errno));
            return 1;
        }
    }

    if (slurp_input(fd) < 0) {
        fprintf(stderr, "less: read/memory error\n");
        if (fd > 0) close(fd);
        return 1;
    }
    if (fd > 0)
        close(fd);

    if (!isatty(1)) {
        size_t i;
        for (i = 0; i < nlines; ++i) {
            if (show_nums)
                printf("%4lu ", (unsigned long)(i + 1));
            puts(buf + lines[i]);
        }
        return 0;
    }

    if (ioctl(1, TIOCGWINSZ, &ws) == 0) {
        if (ws.ws_row >= 4) rows = ws.ws_row;
        if (ws.ws_col >= 20) cols = ws.ws_col;
    }
    page = (size_t)(rows - 1);

    if (!isatty(0)) {
        ttyfd = open("/dev/tty", O_RDONLY);
        if (ttyfd < 0)
            ttyfd = 0;
    }
    if (tcgetattr(ttyfd, &orig) == 0) {
        raw = orig;
        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        tcsetattr(ttyfd, TCSANOW, &raw);
        have_tty_saved = 1;
    }

    for (;;) {
        unsigned char ch = 0;
        int r;
        draw_page(top, rows, cols, name, msg);
        msg[0] = '\0';
        r = read(ttyfd, &ch, 1);
        if (r <= 0)
            break;
        ch &= 0x7F;
        if (ch == 'q' || ch == 'Q' || ch == 3 || ch == 4)
            break;
        if (ch == ' ' || ch == 'f' || ch == 6) {
            if (top + page < nlines)
                top += page;
            else if (quit_eof)
                break;
        } else if (ch == 'b' || ch == 2) {
            top = (top > page) ? top - page : 0;
        } else if (ch == '\r' || ch == '\n' || ch == 'j' || ch == 14) {
            if (top + page < nlines)
                ++top;
        } else if (ch == 'k' || ch == 16) {
            if (top > 0)
                --top;
        } else if (ch == 'g') {
            top = 0;
        } else if (ch == 'G') {
            top = (nlines > page) ? nlines - page : 0;
        } else if (ch == '/') {
            size_t pl = 0, found = 0;
            int sr;
            fputs("\n/", stdout);
            fflush(stdout);
            while (pl + 1 < sizeof pat) {
                unsigned char kc = 0;
                if (read(ttyfd, &kc, 1) <= 0)
                    break;
                kc &= 0x7F;
                if (kc == '\r' || kc == '\n')
                    break;
                if (kc == 8 || kc == 127) {
                    if (pl > 0) {
                        --pl;
                        fputs("\b \b", stdout);
                        fflush(stdout);
                    }
                    continue;
                }
                if (kc >= 0x20 && kc <= 0x7E) {
                    pat[pl++] = (char)kc;
                    putchar((int)kc);
                    fflush(stdout);
                }
            }
            pat[pl] = '\0';
            if (pl > 0) {
                sr = search_from(pat, top, &found);
                if (sr > 0)
                    top = found;
                else
                    strcpy(msg, sr < 0 ? "Bad regex" : "Pattern not found");
            }
        } else if (ch == 'n' && pat[0]) {
            size_t found = 0;
            int sr = search_from(pat, top + 1, &found);
            if (sr > 0)
                top = found;
            else
                strcpy(msg, "Pattern not found");
        }
    }

    if (have_tty_saved)
        tcsetattr(ttyfd, TCSANOW, &orig);
    if (ttyfd > 0)
        close(ttyfd);
    putchar('\n');
    return 0;
}
