/* crtblank -- console idle blanker / CRT screensaver (A2-1468,
 * P2-CRT-SCREENSAVER).
 *
 *   crtblank [-n] [-t seconds] [-m|--mousetext] [-c|--clock]
 *
 * Waits for console input with maux_poll() tick-slept deadlines (no busy
 * spin, no CPU while idle), then protects the phosphor: the default mode
 * clears the screen; -m and/or -c draw a MouseText Apple glyph ($40 $41)
 * and/or a compact HH:MM clock that walks the screen one frame every 2 s,
 * so no cell holds a lit pixel.  Any key (or SIGINT/SIGTERM/SIGHUP) wakes
 * it: the screen is cleared and homed, termios and fd 1's mode are
 * restored, and it exits 0.
 *
 * -n starts the saver immediately (deterministic scripted runs, e.g. the
 * MAME smoke) and prints "crtblank: awake" after the wake.
 *
 * The maux console documents ESC[2J, ESC[H and ESC[r;cH only: there is no
 * cursor hide/show and no save/restore, so "restore" is clear+home.  The
 * MouseText pair needs fd 1 in binary mode (text mode sets bit 7).
 *
 * 0 kernel bytes: userland only (SYS_POLL, SYS_TICK, SYS_TTYGEO,
 * SYS_TTYMODE; the direct kernel's console is pollable per A2-885).
 */
#include <errno.h>
#include <kstat.h>
#include <maux.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "crtblank_core.h"

#define CB_STDIN  0
#define CB_STDOUT 1
#define CB_STDERR 2

static volatile sig_atomic_t cb_stop;

static void cb_on_signal(int sig)
{
    (void)sig;
    cb_stop = 1;
}

static void cb_write_str(int fd, const char *s)
{
    unsigned left = (unsigned)strlen(s);
    const char *p = s;

    while (left) {
        int w = (int)write(fd, p, (int)left);
        if (w <= 0)
            return;
        p += w;
        left -= (unsigned)w;
    }
}

static int cb_out(const char *buf, int n)
{
    int off = 0;

    while (off < n) {
        int w = (int)write(CB_STDOUT, buf + off, n - off);
        if (w <= 0)
            return -1;
        off += w;
    }
    return 0;
}

static void cb_usage(int fd)
{
    cb_write_str(fd,
        "usage: crtblank [-n] [-t seconds] [-m|--mousetext] [-c|--clock]\n"
        "  -t SECONDS  idle time before the saver starts (default 300, 1..86400)\n"
        "  -n          start the saver at once (test mode; wake on a key)\n"
        "  -m          MouseText mode: a moving Apple glyph ($40 $41)\n"
        "  -c          clock mode: a moving HH:MM clock\n"
        "  -h          this help\n"
        "Any key wakes; the screen is cleared and the terminal restored.\n");
}

static unsigned long cb_now(void)
{
    struct maux_tickinfo t;

    return maux_tick(&t) == 0 ? t.ticks : 0UL;
}

/* Wall time from SYS_CLOCK; the 60 Hz tick uptime when there is no clock
 * card (the direct image may have none). */
static unsigned long cb_clock_secs(void)
{
    time_t t = time((time_t *)0);

    if (t != (time_t)-1)
        return (unsigned long)t;
    return cb_now() / 60UL;
}

/* Wait for console input.  deadline is an absolute 60 Hz tick count, or 0
 * to block.  Returns 1 ready (the key is consumed), 0 on the deadline, -1
 * on a stop signal or error. */
static int cb_wait(unsigned long deadline)
{
    int r;
    unsigned char ch;

    if (cb_stop)
        return -1;
    r = maux_poll(MAUX_POLL_FD(CB_STDIN), deadline);
    if (r < 0) {
        struct pollfd p;
        int ms = -1;

        if (errno == EINTR)
            return -1;
        /* The console is not pollable on this kernel (no SYS_POLL, or no
         * direct-console patch): poll() carries the fd-kind handling, and a
         * blocking read is the last resort (which has no idle timeout). */
        p.fd = CB_STDIN;
        p.events = POLLIN;
        p.revents = 0;
        if (deadline) {
            unsigned long now = cb_now();
            if (now) {
                long left = (long)(deadline - now);
                ms = left <= 0 ? 0 : (int)((left * 50L + 2L) / 3L);
            }
        }
        r = poll(&p, 1, ms);
        if (r < 0) {
            if (errno == EINTR)
                return -1;
            r = (int)read(CB_STDIN, &ch, 1);
            return r >= 0 ? 1 : -1;     /* EOF wakes too */
        }
        if (r == 0)
            return 0;
    }
    if (r == 0)
        return 0;
    (void)read(CB_STDIN, &ch, 1);       /* consume the wake key */
    return 1;
}

static int cb_draw(const struct cb_cfg *cfg, const struct cb_mover *m)
{
    char seq[24], text[CB_GLYPH_CLOCK_LEN + 1];
    int n;

    n = cb_s_clear(seq, sizeof seq);
    if (n < 0 || cb_out(seq, n) < 0)
        return -1;
    if (cfg->flags & CB_GLYPH) {
        n = cb_s_move(seq, sizeof seq, (unsigned)m->y + 1u, (unsigned)m->x + 1u);
        if (n < 0 || cb_out(seq, n) < 0)
            return -1;
        n = cb_s_glyph(text, sizeof text);
        if (n < 0)
            return -1;
        (void)maux_set_binary(CB_STDOUT, 1);
        if (cb_out(text, n) < 0) {
            (void)maux_set_binary(CB_STDOUT, 0);
            return -1;
        }
        (void)maux_set_binary(CB_STDOUT, 0);
    }
    if (cfg->flags & CB_CLOCK) {
        unsigned col = (unsigned)m->x + 1u;

        if (cfg->flags & CB_GLYPH)
            col += (unsigned)CB_GLYPH_LEN + 1u;
        n = cb_s_move(seq, sizeof seq, (unsigned)m->y + 1u, col);
        if (n < 0 || cb_out(seq, n) < 0)
            return -1;
        n = cb_fmt_clock(text, sizeof text, cb_clock_secs());
        if (n < 0 || cb_out(text, n) < 0)
            return -1;
    }
    return 0;
}

/* The saver itself: blank waits on one clear; glyph/clock redraw a frame
 * every CB_FRAME_TICKS.  Returns 1 on a key, -1 on a stop signal or error. */
static int cb_run_saver(const struct cb_cfg *cfg, unsigned char cols,
                        unsigned char rows)
{
    struct cb_mover m;
    char seq[24];
    unsigned char width;
    int n, r;
    unsigned long next;

    if (cfg->flags == 0) {
        n = cb_s_clear(seq, sizeof seq);
        if (n < 0 || cb_out(seq, n) < 0)
            return -1;
        return cb_wait(0);
    }

    if (cfg->flags & CB_GLYPH)
        width = (cfg->flags & CB_CLOCK) ? CB_GLYPH_CLOCK_LEN : CB_GLYPH_LEN;
    else
        width = CB_CLOCK_LEN;
    cb_mover_init(&m, width, cols);

    for (;;) {
        if (cb_draw(cfg, &m) < 0)
            return -1;
        next = cb_now();
        next = next ? next + CB_FRAME_TICKS : 0UL;
        r = cb_wait(next);
        if (r != 0)
            return r;
        cb_mover_step(&m, cols, rows);
    }
}

int main(int argc, char **argv)
{
    struct cb_cfg cfg;
    struct maux_ttygeo geo;
    struct termios orig, raw;
    unsigned char cols = 80, rows = 24;
    char seq[24];
    int have_tty = 0, prev_bin = -1, drew = 0, rc, n;

    rc = cb_parse(argc, argv, &cfg);
    if (rc == -2) {
        cb_usage(CB_STDOUT);
        return 0;
    }
    if (rc != 0) {
        cb_usage(CB_STDERR);
        return 2;
    }

    if (maux_ttygeo(CB_STDIN, &geo) == 0 && geo.cols && geo.rows) {
        cols = geo.cols;
        rows = geo.rows;
    }

    signal(SIGINT, cb_on_signal);
    signal(SIGTERM, cb_on_signal);
    signal(SIGHUP, cb_on_signal);

    if (tcgetattr(CB_STDIN, &orig) == 0) {
        raw = orig;
        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        if (tcsetattr(CB_STDIN, TCSANOW, &raw) == 0)
            have_tty = 1;
    }
    prev_bin = maux_set_binary(CB_STDOUT, 0);

    if (!cfg.immediate) {
        unsigned long deadline = cb_now();

        if (deadline)
            deadline += cfg.timeout * 60UL;
        rc = cb_wait(deadline);
        if (rc != 0)
            goto restore;       /* key before the saver (nothing drawn), or signal */
    }

    rc = cb_run_saver(&cfg, cols, rows);
    drew = 1;

restore:
    if (drew) {
        n = cb_s_clear(seq, sizeof seq);
        if (n > 0)
            (void)cb_out(seq, n);
        if (cfg.immediate && rc > 0)
            cb_write_str(CB_STDOUT, "crtblank: awake\r");
    }
    if (have_tty)
        (void)tcsetattr(CB_STDIN, TCSANOW, &orig);
    if (prev_bin >= 0)
        (void)maux_set_binary(CB_STDOUT, prev_bin);
    return cb_stop ? 0 : (rc < 0 ? 1 : 0);
}
