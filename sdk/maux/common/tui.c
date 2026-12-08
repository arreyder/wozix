/* tui.c -- a small curses-like layer for maux programs (A2-655).
 *
 * Separate object in libmaux.a: it carries -ffunction-sections and the link
 * runs --gc-sections, so a program that never calls libtui pays 0 bytes. The
 * escape/box strings come from tui_core.h, which is host-tested byte-for-byte.
 *
 * Output is buffered: cells append to one buffer and tui_refresh() writes it
 * once. The maux console documents ESC[2J, ESC[H and ESC[r;cH only, so
 * tui_clrtoeol() and the SGR attributes are emitted for completeness but a
 * backend may ignore them.
 */
#include <maux.h>
#include <kstat.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tui.h"

#define TUI_BUF 512

static char tui_buf[TUI_BUF];
static unsigned tui_blen;
static int tui_active;
static int tui_rows_n = 24;
static int tui_cols_n = 80;
static struct tui_glyphs tui_g_now;
static struct tui_glyphs tui_g_mt;
static int tui_have_mt;

static void tui_put(const char *s, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; i++) {
        if (tui_blen == TUI_BUF)
            tui_refresh();
        if (tui_blen < TUI_BUF)
            tui_buf[tui_blen++] = s[i];
    }
}

void tui_refresh(void)
{
    if (tui_blen) {
        (void)write(1, tui_buf, (int)tui_blen);
        tui_blen = 0;
    }
}

int tui_initscr(void)
{
    struct maux_ttygeo g;

    tui_blen = 0;
    tui_g_now = tui_glyphs_ascii();
    tui_have_mt = 0;
    if (maux_ttygeo(0, &g) == 0 && g.cols && g.rows) {
        tui_cols_n = g.cols;
        tui_rows_n = g.rows;
        tui_active = 1;
        return 0;
    }
    tui_cols_n = 80;
    tui_rows_n = 24;
    return -1;      /* not a tty: geometry stays at the default */
}

void tui_endwin(void)
{
    char seq[8];
    tui_refresh();
    tui_s_attr(seq, sizeof seq, TUI_ATTR_NORMAL);
    (void)write(1, seq, (int)strlen(seq));
    tui_active = 0;
}

void tui_move(int row, int col)
{
    char seq[24];
    unsigned n = (unsigned)tui_s_move(seq, sizeof seq, row, col);
    tui_put(seq, n);
}

void tui_addch(int ch)
{
    char c = (char)ch;
    tui_put(&c, 1);
}

void tui_addstr(const char *s)
{
    if (s)
        tui_put(s, (unsigned)strlen(s));
}

void tui_clear(void)
{
    char seq[16];
    unsigned n = (unsigned)tui_s_clear(seq, sizeof seq);
    tui_put(seq, n);
}

void tui_clrtoeol(void)
{
    char seq[8];
    unsigned n = (unsigned)tui_s_clrtoeol(seq, sizeof seq);
    tui_put(seq, n);
}

void tui_attron(int attr)
{
    char seq[8];
    unsigned n = (unsigned)tui_s_attr(seq, sizeof seq, attr);
    tui_put(seq, n);
}

void tui_attroff(int attr)
{
    char seq[8];
    (void)attr;   /* one reset sequence turns every attribute off */
    tui_put(seq, (unsigned)tui_s_attr(seq, sizeof seq, TUI_ATTR_NORMAL));
}

static int tui_uint(unsigned long v, unsigned base)
{
    char b[12];
    int i = 0, n;
    if (v == 0) {
        tui_addch('0');
        return 1;
    }
    while (v && i < (int)sizeof b) {
        unsigned d = (unsigned)(v % base);
        b[i++] = (char)(d < 10 ? '0' + d : 'a' + (d - 10));
        v /= base;
    }
    n = i;
    while (i-- > 0)
        tui_addch(b[i]);
    return n;
}

static int tui_int(long v)
{
    int n = 0;
    unsigned long u;
    if (v < 0) {
        tui_addch('-');
        n = 1;
        u = (unsigned long)(-(v + 1)) + 1UL;
    } else {
        u = (unsigned long)v;
    }
    return n + tui_uint(u, 10);
}

int tui_printw(const char *fmt, ...)
{
    va_list ap;
    int n = 0;

    if (!fmt)
        return 0;
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            tui_addch(*fmt);
            n++;
            continue;
        }
        fmt++;
        switch (*fmt) {
        case 'd': n += tui_int((long)va_arg(ap, int)); break;
        case 'u': n += tui_uint((unsigned long)va_arg(ap, unsigned), 10); break;
        case 'x': n += tui_uint((unsigned long)va_arg(ap, unsigned), 16); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            tui_addstr(s);
            n += (int)strlen(s);
            break;
        }
        case 'c': tui_addch(va_arg(ap, int)); n++; break;
        case '%': tui_addch('%'); n++; break;
        case '\0': fmt--; break;
        default: tui_addch('%'); tui_addch(*fmt); n += 2; break;
        }
    }
    va_end(ap);
    return n;
}

void tui_box(int row, int col, int h, int w, int mouse_text)
{
    static char line[128];
    const struct tui_glyphs *g = (mouse_text && tui_have_mt) ? &tui_g_mt : &tui_g_now;
    int i;

    if (h < 2 || w < 2)
        return;
    tui_move(row, col);
    tui_put(line, (unsigned)tui_s_top(line, sizeof line, g, w));
    for (i = 1; i < h - 1; i++) {
        tui_move(row + i, col);
        tui_put(line, (unsigned)tui_s_sides(line, sizeof line, g, w));
    }
    tui_move(row + h - 1, col);
    tui_put(line, (unsigned)tui_s_bottom(line, sizeof line, g, w));
}

void tui_set_glyphs(const struct tui_glyphs *g)
{
    if (g) {
        tui_g_mt = *g;
        tui_have_mt = 1;
    }
}

int tui_getch(void)
{
    unsigned char c;
    if (read(0, &c, 1) != 1)
        return -1;
    return (int)c;
}

int tui_getch_nb(void)
{
    struct maux_tickinfo t;
    unsigned long now;
    unsigned char c;

    now = maux_tick(&t) == 0 ? t.ticks : 0;
    if (maux_poll(MAUX_POLL_FD(0), now) <= 0)
        return -1;   /* 0: nothing ready; -1: the console tty cannot be polled */
    if (read(0, &c, 1) != 1)
        return -1;
    return (int)c;
}

int tui_rows(void) { return tui_rows_n; }
int tui_cols(void) { return tui_cols_n; }
