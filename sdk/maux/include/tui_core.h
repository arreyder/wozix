/* tui_core.h -- pure-C escape-sequence and box generation for libtui (A2-655).
 *
 * SDK-internal: no SDK headers, no syscalls, so the same code is compiled into
 * the target library and unit-tested on the host with gcc. Every function
 * writes a NUL-terminated string into a caller buffer of `cap` bytes and
 * returns the number of bytes stored (excluding the NUL), i.e. strlen(out);
 * 0 when cap == 0. Truncation is therefore visible as a shorter return.
 *
 * Only these sequences are used. ESC[2J, ESC[H and ESC[r;cH are the ones the
 * maux console actually documents (see apps/maux/iotop.c); ESC[K and the SGR
 * attribute sequences are emitted because the brief asks for them, but a
 * backend may ignore them -- see the A2-655 report.
 */
#ifndef TUI_CORE_H
#define TUI_CORE_H

#include <stdio.h>
#include <string.h>

#define TUI_ATTR_NORMAL  0
#define TUI_ATTR_REVERSE 1
#define TUI_ATTR_BOLD    2

/* Box-drawing characters, caller-selectable so a MouseText set can be
 * supplied without this header inventing code points (see tui_set_glyphs). */
struct tui_glyphs {
    char tl, tr, bl, br;   /* corners */
    char hz;               /* horizontal */
    char vt;               /* vertical */
};

/* The portable ASCII set: +---+ / | ... |. Filled through a pointer because
 * cc65 cannot return a 6-byte struct by value (the SDK header probe checks
 * every header under maux-cl65). */
static inline void tui_glyphs_ascii(struct tui_glyphs *g)
{
    g->tl = '+'; g->tr = '+'; g->bl = '+'; g->br = '+';
    g->hz = '-'; g->vt = '|';
}

static inline char *tui_end(char *out, unsigned int cap, unsigned int at)
{
    if (!out || cap == 0)
        return out;
    out[at < cap ? at : cap - 1] = '\0';
    return out;
}

/* Append one byte; returns the new write position (never past cap). */
static inline unsigned int tui_app(char *out, unsigned int cap, unsigned int at, char c)
{
    if (at + 1 < cap)
        out[at] = c;
    return at + 1;
}

/* A fixed sequence. */
static inline int tui_s_put(char *out, unsigned int cap, const char *s)
{
    unsigned int i, n;
    if (cap == 0)
        return 0;
    n = (unsigned int)strlen(s);
    for (i = 0; i < n && i + 1 < cap; i++)
        out[i] = s[i];
    tui_end(out, cap, i);
    return (int)i;
}

/* Cursor to (row, col), zero-based in, 1-based on the wire. */
static inline int tui_s_move(char *out, unsigned int cap, int row, int col)
{
    int n;
    if (cap == 0)
        return 0;
    n = snprintf(out, cap, "\033[%d;%dH", (row < 0 ? 0 : row) + 1, (col < 0 ? 0 : col) + 1);
    if (n < 0) {
        out[0] = '\0';
        return 0;
    }
    return (int)strlen(out);
}

/* The documented clear: erase the screen and home the cursor. */
static inline int tui_s_clear(char *out, unsigned int cap)
{
    return tui_s_put(out, cap, "\033[2J\033[H");
}

static inline int tui_s_home(char *out, unsigned int cap)
{
    return tui_s_put(out, cap, "\033[H");
}

/* Erase from the cursor to the end of the line (a backend may ignore it). */
static inline int tui_s_clrtoeol(char *out, unsigned int cap)
{
    return tui_s_put(out, cap, "\033[K");
}

/* Select one attribute; TUI_ATTR_NORMAL resets everything. */
static inline int tui_s_attr(char *out, unsigned int cap, int attr)
{
    if (attr == TUI_ATTR_REVERSE)
        return tui_s_put(out, cap, "\033[7m");
    if (attr == TUI_ATTR_BOLD)
        return tui_s_put(out, cap, "\033[1m");
    return tui_s_put(out, cap, "\033[0m");
}

/* Top border of a w-column box: tl hz*(w-2) tr. w < 2 is clamped to 2. */
static inline int tui_s_top(char *out, unsigned int cap, const struct tui_glyphs *g, int w)
{
    unsigned int at = 0;
    int i;
    if (cap == 0)
        return 0;
    if (w < 2)
        w = 2;
    at = tui_app(out, cap, at, g->tl);
    for (i = 0; i < w - 2; i++)
        at = tui_app(out, cap, at, g->hz);
    at = tui_app(out, cap, at, g->tr);
    return (int)(tui_end(out, cap, at), at < cap ? at : cap - 1);
}

/* Bottom border: bl hz*(w-2) br. */
static inline int tui_s_bottom(char *out, unsigned int cap, const struct tui_glyphs *g, int w)
{
    unsigned int at = 0;
    int i;
    if (cap == 0)
        return 0;
    if (w < 2)
        w = 2;
    at = tui_app(out, cap, at, g->bl);
    for (i = 0; i < w - 2; i++)
        at = tui_app(out, cap, at, g->hz);
    at = tui_app(out, cap, at, g->br);
    return (int)(tui_end(out, cap, at), at < cap ? at : cap - 1);
}

/* One empty interior row: vt, spaces, vt. */
static inline int tui_s_sides(char *out, unsigned int cap, const struct tui_glyphs *g, int w)
{
    unsigned int at = 0;
    int i;
    if (cap == 0)
        return 0;
    if (w < 2)
        w = 2;
    at = tui_app(out, cap, at, g->vt);
    for (i = 0; i < w - 2; i++)
        at = tui_app(out, cap, at, ' ');
    at = tui_app(out, cap, at, g->vt);
    return (int)(tui_end(out, cap, at), at < cap ? at : cap - 1);
}

#endif /* TUI_CORE_H */
