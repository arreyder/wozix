/* crtblank_core.h -- pure, host-testable core for crtblank(1) (A2-1468).
 *
 * No SDK calls and no I/O: apps/maux/crtblank.c includes this for the guest
 * build and apps/maux/crtblank_host_test.c drives exactly the same code on
 * the host (scripts/test-host-scripts.sh, the crtblank section).  It holds
 *
 *   - the command-line parser and timeout validation,
 *   - the bounded moving anchor of the screensaver modes, and
 *   - the console byte sequences.
 *
 * The maux console documents ESC[2J (erase all), ESC[H (home) and ESC[r;cH
 * (position) only: there is no cursor hide/show and no save/restore, so
 * "restore" is clear+home.
 *
 * MouseText: the Apple glyph is the pair $40 $41 (left/right half).  Text
 * mode sets bit 7 on output bytes, so cb_s_glyph() returns the raw pair for
 * the caller to write with fd 1 in binary mode (maux_set_binary);
 * cb_s_move()/cb_fmt_clock() return normal text.
 */
#ifndef CRTBLANK_CORE_H
#define CRTBLANK_CORE_H

#include <string.h>

#define CB_DEFAULT_TIMEOUT 300UL
#define CB_MAX_TIMEOUT     86400UL     /* one day */
#define CB_FRAME_TICKS     120UL       /* 2 s at the 60 Hz tick */
#define CB_GLYPH_LEN       2           /* $40 $41 */
#define CB_CLOCK_LEN       5           /* HH:MM */
#define CB_GLYPH_CLOCK_LEN 8           /* glyph, space, clock */
#define CB_INHIBIT_PATH    "/tmp/crtblank.inhibit"

/* Saver modes: the default (0) is a clean blank; glyph and clock combine. */
#define CB_BLANK 0
#define CB_GLYPH 1
#define CB_CLOCK 2

/* One-shot CLI actions (A2-4135); CB_ACT_RUN runs the saver. */
#define CB_ACT_RUN     0
#define CB_ACT_INHIBIT 1
#define CB_ACT_ALLOW   2
#define CB_ACT_STATUS  3

struct cb_cfg {
    unsigned long timeout;   /* idle seconds before the saver starts */
    int immediate;           /* -n: start the saver at once */
    int flags;               /* CB_GLYPH | CB_CLOCK; 0 = blank */
    int action;              /* CB_ACT_*: run saver or one-shot flag */
};

/* The saver anchor: a width-cell window that walks each row left to right
 * and wraps to the next row.  x never exceeds cols-width, so the last cell
 * of a row is never touched (no autowrap) and y never reaches rows (no
 * scroll). */
struct cb_mover {
    unsigned char x, y, width;
};

/* ---- buffer helpers ---------------------------------------------------- */

/* Copy len bytes and NUL-terminate.  Returns len, or -1 (nothing written)
 * when the buffer cannot hold len + 1. */
static int cb_put(char *buf, unsigned n, const char *s, unsigned len)
{
    if (!buf || n < len + 1u)
        return -1;
    memcpy(buf, s, len);
    buf[len] = '\0';
    return (int)len;
}

/* ---- parsing ----------------------------------------------------------- */

/* "SECONDS" as 1..CB_MAX_TIMEOUT (digits only, leading zeros allowed).
 * Returns 1 on success, 0 on failure. */
static int cb_parse_seconds(const char *s, unsigned long *out)
{
    unsigned long v = 0;
    unsigned i;

    if (!s || !s[0])
        return 0;
    for (i = 0; s[i]; ++i) {
        unsigned long d;
        if (s[i] < '0' || s[i] > '9')
            return 0;
        d = (unsigned long)(s[i] - '0');
        if (v > 8640UL || (v == 8640UL && d > 0UL))
            return 0;
        v = v * 10UL + d;
    }
    if (v < 1UL)
        return 0;
    *out = v;
    return 1;
}

/* Parse argv into cfg (which is filled with the defaults first).
 * Returns 0, -1 on a bad argument (usage to stderr, exit 2), or -2 for
 * -h/--help (usage to stdout, exit 0). */
static int cb_parse(int argc, char **argv, struct cb_cfg *cfg)
{
    int i;

    cfg->timeout = CB_DEFAULT_TIMEOUT;
    cfg->immediate = 0;
    cfg->flags = 0;
    cfg->action = CB_ACT_RUN;

    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0)
            return -2;
        if (strcmp(a, "--inhibit") == 0) {
            cfg->action = CB_ACT_INHIBIT;
            continue;
        }
        if (strcmp(a, "--allow") == 0) {
            cfg->action = CB_ACT_ALLOW;
            continue;
        }
        if (strcmp(a, "--status") == 0) {
            cfg->action = CB_ACT_STATUS;
            continue;
        }
        if (strcmp(a, "-n") == 0) {
            cfg->immediate = 1;
            continue;
        }
        if (strcmp(a, "-m") == 0 || strcmp(a, "--mousetext") == 0) {
            cfg->flags |= CB_GLYPH;
            continue;
        }
        if (strcmp(a, "-c") == 0 || strcmp(a, "--clock") == 0) {
            cfg->flags |= CB_CLOCK;
            continue;
        }
        if (strcmp(a, "-t") == 0 || strcmp(a, "--timeout") == 0) {
            if (i + 1 >= argc || !cb_parse_seconds(argv[++i], &cfg->timeout))
                return -1;
            continue;
        }
        if (strncmp(a, "--timeout=", 10) == 0) {
            if (!cb_parse_seconds(a + 10, &cfg->timeout))
                return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

/* ---- the moving anchor ------------------------------------------------- */

static void cb_mover_init(struct cb_mover *m, unsigned char width,
                          unsigned char cols)
{
    if (width < 1)
        width = 1;
    if (width > cols)
        width = cols;          /* degenerate geometry: stay on the row */
    m->width = width;
    m->x = 0;
    m->y = 0;
}

static void cb_mover_step(struct cb_mover *m, unsigned char cols,
                          unsigned char rows)
{
    unsigned char maxx = m->width >= cols ? 0 : (unsigned char)(cols - m->width);

    if (m->x >= maxx) {
        m->x = 0;
        m->y = (unsigned char)(m->y + 1);
        if (m->y >= rows)
            m->y = 0;
    } else {
        m->x = (unsigned char)(m->x + 1);
    }
}

/* ---- modifier-key wake (A2-2010) --------------------------------------- */
/*
 * Enhanced //e modifier inputs (game-port PB lines, read-only):
 *   $C061 bit7 = 1 while Open-Apple is pressed (active-high)
 *   $C062 bit7 = 1 while Closed-Apple is pressed (active-high)
 *   $C063 bit7 = 0 while Shift is pressed on IIe shift-key-mod hardware
 *                (active-low; bit7 = 1 at rest).  Without the mod PB2 is
 *                not driven by Shift at all, so its resting level is
 *                whatever the board/pull hardware gives -- it must never
 *                be treated as "pressed" on its own.  Hence the watch
 *                below wakes only on a debounced transition into the
 *                pressed state from the state sampled when the saver was
 *                entered: a key already held (or a stuck/floating line)
 *                at entry is the resting baseline and cannot wake until
 *                it has been seen released and pressed again.
 */
#define CB_MOD_SHIFT  1
#define CB_MOD_OPEN   2
#define CB_MOD_CLOSED 4
#define CB_MOD_ALL    (CB_MOD_SHIFT | CB_MOD_OPEN | CB_MOD_CLOSED)

/* Normalise the three raw register bytes to a pressed-mask. */
static unsigned char cb_mod_pressed(unsigned char c061, unsigned char c062,
                                    unsigned char c063)
{
    unsigned char m = 0;

    if ((c063 & 0x80u) == 0)
        m |= CB_MOD_SHIFT;          /* active-low */
    if (c061 & 0x80u)
        m |= CB_MOD_OPEN;           /* active-high */
    if (c062 & 0x80u)
        m |= CB_MOD_CLOSED;         /* active-high */
    return m;
}

struct cb_modwatch {
    unsigned char armed;     /* bits seen released since seeding */
    unsigned char cand;      /* candidate newly-pressed mask */
    unsigned char count;     /* consecutive polls seeing cand */
    int seeded;
};

static void cb_modwatch_seed(struct cb_modwatch *w, unsigned char pressed)
{
    w->armed = (unsigned char)~pressed & CB_MOD_ALL;
    w->cand = 0;
    w->count = 0;
    w->seeded = 1;
}

/* Poll once with the current pressed-mask.  Returns 1 when an armed
 * modifier has been seen pressed on CB_MOD_POLLS consecutive polls
 * (debounce against a floating PB2), else 0.  The first poll after
 * seeding only establishes the baseline. */
#define CB_MOD_POLLS 2
static int cb_modwatch_update(struct cb_modwatch *w, unsigned char pressed)
{
    unsigned char fresh;

    if (!w->seeded) {
        cb_modwatch_seed(w, pressed);
        return 0;
    }
    w->armed |= (unsigned char)~pressed & CB_MOD_ALL;  /* re-arm on release */
    fresh = (unsigned char)(pressed & w->armed);
    if (!fresh) {
        w->cand = 0;
        w->count = 0;
        return 0;
    }
    if (fresh != w->cand) {
        w->cand = fresh;
        w->count = 1;
        return 0;
    }
    return ++w->count >= CB_MOD_POLLS;
}

/* ---- sequences and text ------------------------------------------------ */

/* ESC[2J ESC[H -- erase all, home. */
static int cb_s_clear(char *buf, unsigned n)
{
    return cb_put(buf, n, "\033[2J\033[H", 7);
}

/* 1..999 decimal, no leading zeros; returns the byte count. */
static unsigned cb_put_num(char *p, unsigned v)
{
    unsigned n = 0;

    if (v > 999u)
        v = 999u;
    if (v >= 100u) {
        p[n++] = (char)('0' + v / 100u);
        v %= 100u;
    }
    if (v >= 10u || n) {
        p[n++] = (char)('0' + v / 10u);
        p[n++] = (char)('0' + v % 10u);
        return n;
    }
    p[n++] = (char)('0' + v);
    return n;
}

/* ESC[row;colH, 1-based. */
static int cb_s_move(char *buf, unsigned n, unsigned row, unsigned col)
{
    char tmp[16];
    unsigned len = 0;

    if (row < 1)
        row = 1;
    if (col < 1)
        col = 1;
    tmp[len++] = '\033';
    tmp[len++] = '[';
    len += cb_put_num(tmp + len, row);
    tmp[len++] = ';';
    len += cb_put_num(tmp + len, col);
    tmp[len++] = 'H';
    return cb_put(buf, n, tmp, len);
}

/* The MouseText Apple logo: $40 $41, written with fd 1 in binary mode. */
static int cb_s_glyph(char *buf, unsigned n)
{
    return cb_put(buf, n, "\100\101", CB_GLYPH_LEN);
}

/* HH:MM from seconds since the epoch, wrapping at 24 h. */
static int cb_fmt_clock(char *buf, unsigned n, unsigned long secs)
{
    char tmp[CB_CLOCK_LEN + 1];
    unsigned h, m;

    if (n < CB_CLOCK_LEN + 1u)
        return -1;
    secs %= 86400UL;
    h = (unsigned)(secs / 3600UL);
    m = (unsigned)((secs % 3600UL) / 60UL);
    tmp[0] = (char)('0' + (h / 10) % 10);
    tmp[1] = (char)('0' + h % 10);
    tmp[2] = ':';
    tmp[3] = (char)('0' + (m / 10) % 10);
    tmp[4] = (char)('0' + m % 10);
    tmp[5] = '\0';
    return cb_put(buf, n, tmp, CB_CLOCK_LEN);
}

#endif /* CRTBLANK_CORE_H */
