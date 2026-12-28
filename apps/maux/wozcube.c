/* wozcube -- spinning 3D cube for Wozix (A2-4083, gh#93 Lane B).
 * Pure integer fixed-point, 80x24 VT/ANSI, diff-batched single write/frame.
 *   wozcube               interactive until q/ESC
 *   wozcube --frames N    render N frames, print WOZCUBE_DONE, exit 0
 *   wozcube --ascii       plain rows/frame (--frames mode; no ANSI)
 *   wozcube -h|--help     usage, exit 0; bad args exit 2
 * Keys: q/ESC quit, space pause/step, +/- speed, a axes, r reset. */
#include <string.h>
#include <unistd.h>
#if defined(__MOS__) || defined(__llvm_mos__)
#include <termios.h>
#include <kstat.h>
#include <maux.h>
#else
#include <termios.h>
#include <time.h>
#include <poll.h>
#include <errno.h>
#endif
#include "cli_help.h"
#include "tui_diff.h"
#include "wozcube_core.h"
#include "wozcube_ascii.h"

/* Frame rows now live in the ASCII backend buffer (A2-4088). */
static char outbuf[4096];
static tui_diff_t diffc;

static void usage(int fd)
{
    const char *u = "usage: wozcube [--frames N] [--backend ascii|--ascii]\n"
                    "  backends: ascii (80x24; --backend ascii = diff ANSI, --ascii = plain)\n"
                    "  (interactive) q quit, space pause, +/- speed, a axes, r reset\n";
    (void)write(fd, u, strlen(u));
}
static unsigned long now_ticks(void)
{
#if defined(__MOS__) || defined(__llvm_mos__)
    struct maux_tickinfo ti;
    return maux_tick(&ti) == 0 ? ti.ticks : 0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)ts.tv_sec * 60UL + (unsigned long)(ts.tv_nsec / 16666666UL);
#endif
}
static int put_str(const char *s) { return (int)write(1, s, strlen(s)); }

/* Wait up to ticks (60Hz) for a key: the key, or -1 for none. Follows
 * top.c key_within: console poll may fail EINVAL on some kernels, in
 * which case pacing still advances via the deadline poll. */
static int wait_key(unsigned ticks)
{
    unsigned char c;
#if defined(__MOS__) || defined(__llvm_mos__)
    struct maux_tickinfo ti;
    int r;
    if (maux_tick(&ti) != 0) return -1;
    r = maux_poll(1, ti.ticks + ticks);
    if (r > 0 && read(0, &c, 1) == 1) return c;
    return -1;
#else
    struct pollfd pfd;
    int r;
    unsigned timeout_ms = ticks * 1000U / 60U;
    if (timeout_ms > 30000U) timeout_ms = 30000U; /* int16-safe clamp (A2-1553) */
    pfd.fd = 0; pfd.events = POLLIN; pfd.revents = 0;
    r = poll(&pfd, 1, (int)timeout_ms);
    if (r > 0 && (pfd.revents & POLLIN) && read(0, &c, 1) == 1) return c;
    (void)errno;
    return -1;
#endif
}

/* Batched diff emit: one write() per frame. A2-4088 optimization:
 * 2-digit row LUT (no per-row division/mod for ESC[row;colH), one
 * strlen per emitted row, and ESC[K only when the row is shorter
 * than 80 cols (full rows already overwrite every cell). Unchanged
 * rows are still suppressed by tui_diff_take's dirty-row cache. */
static const char woz_row2[25][2] = {
    {'0','1'},{'0','2'},{'0','3'},{'0','4'},{'0','5'},{'0','6'},{'0','7'},{'0','8'},{'0','9'},
    {'1','0'},{'1','1'},{'1','2'},{'1','3'},{'1','4'},{'1','5'},{'1','6'},{'1','7'},{'1','8'},{'1','9'},
    {'2','0'},{'2','1'},{'2','2'},{'2','3'},{'2','4'}};
static void emit_diff(void)
{
    int n = 0, r;
    tui_diff_begin(&diffc, 0, 0);
    for (r = 0; r < WOZ_ROWS; r++) {
        if (tui_diff_take(&diffc, r, woz_ascii_buf[r])) {
            char esc[8]; int m = 0;
            size_t len = strlen(woz_ascii_buf[r]);
            esc[m++] = '\033'; esc[m++] = '[';
            esc[m++] = woz_row2[r][0]; esc[m++] = woz_row2[r][1];
            esc[m++] = ';'; esc[m++] = '1'; esc[m++] = 'H';
            if (n + m + (int)len + 4 < (int)sizeof outbuf) {
                memcpy(outbuf + n, esc, (size_t)m); n += m;
                memcpy(outbuf + n, woz_ascii_buf[r], len); n += (int)len;
                if (len < WOZ_COLS) {
                    outbuf[n++] = '\033'; outbuf[n++] = '['; outbuf[n++] = 'K';
                }
            }
        }
    }
    (void)tui_diff_end(&diffc, WOZ_ROWS);
    if (n) (void)write(1, outbuf, (size_t)n);
}
static void emit_ascii(void)
{
    int n = 0, r;
    for (r = 0; r < WOZ_ROWS; r++) {
        size_t len = strlen(woz_ascii_buf[r]);
        if (n + (int)len + 1 < (int)sizeof outbuf) {
            memcpy(outbuf + n, woz_ascii_buf[r], len); n += (int)len;
            outbuf[n++] = '\n';
        }
    }
    if (n) (void)write(1, outbuf, (size_t)n);
}
/* Build the HUD line (same text as core woz_render row 23). */
static void woz_build_hud(char *buf, const woz_state_t *s, unsigned fps_x10)
{
    char *p = buf; const char *pre; uint32_t v; char tmp[12]; int n = 0, k;
    pre = "WOZCUBE frame="; while (*pre) *p++ = *pre++;
    v = s->frame; if (!v) tmp[n++] = '0';
    while (v) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (k = n - 1; k >= 0; k--) *p++ = tmp[k];
    pre = " fps="; while (*pre) *p++ = *pre++;
    v = fps_x10 / 10u; n = 0; if (!v) tmp[n++] = '0';
    while (v) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (k = n - 1; k >= 0; k--) *p++ = tmp[k];
    *p++ = '.'; *p++ = (char)('0' + (fps_x10 % 10u));
    pre = s->axes ? "  [space]pause [+/-]speed [a]axes [q]quit"
                  : "  XY    [space]pause [+/-]speed [a]axes [q]quit";
    while (*pre && p < buf + WOZ_COLS) *p++ = *pre++;
    *p = '\0';
}
/* Render one frame through the backend interface (A2-4088): geom
 * projection at the backend's viewport, edges+vertices drawn via
 * callbacks. Geometry source is woz_project(); for 80x24 aspect 1x1
 * the legacy core renderer yields identical cells (host-tested). */
static void woz_render_backend(const woz_backend_t *be, const woz_state_t *s,
                               unsigned fps_x10)
{
    woz_pt_t pts[8];
    char hud[WOZ_COLS + 1];
    int e;
    woz_project(s, be->width, be->height, be->aspect_x, be->aspect_y, pts);
    be->begin_frame();
    for (e = 0; e < 12; e++) {
        int a = woz_edges[e][0], b = woz_edges[e][1];
        uint8_t d = pts[a].depth < pts[b].depth ? pts[a].depth : pts[b].depth;
        be->draw_edge(pts[a].x, pts[a].y, pts[b].x, pts[b].y, d);
    }
    for (e = 0; e < 8; e++) be->draw_vertex(pts[e].x, pts[e].y, pts[e].depth);
    woz_build_hud(hud, s, fps_x10);
    be->set_hud(hud);
    (void)be->end_frame();
}
static void fmt_u32(char *p, uint32_t v)
{
    char tmp[12]; int n = 0, k;
    if (!v) tmp[n++] = '0';
    while (v) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (k = n - 1; k >= 0; k--) *p++ = tmp[k];
    *p = '\0';
}

int main(int argc, char **argv)
{
    uint32_t frames = 0; int has_frames = 0, ascii = 0, pr;
    const char *backend_name = NULL;
    const woz_backend_t *be = &woz_ascii_backend;
    woz_state_t st;
    unsigned long t0, t1;
    uint32_t done = 0;

    if (cli_help(argc, argv, CLI_H_PLAIN)) { usage(1); return 0; }
    pr = woz_parse(argc, argv, &frames, &has_frames, &ascii, &backend_name);
    if (pr == 1) { usage(1); return 0; }
    if (pr != 0) { usage(2); return 2; }
    if (backend_name && !woz_streq(backend_name, "ascii")) {
        const char *bad = "wozcube: unknown backend; supported backends: ascii\n";
        (void)write(2, bad, strlen(bad));
        return 2;
    }
    if (be->init() != 0) return 2;

    woz_init(&st);
    tui_diff_reset(&diffc);
    t0 = now_ticks();

    if (has_frames) {
        uint32_t i;
        for (i = 0; i < frames; i++) {
            uint32_t el = (uint32_t)(now_ticks() - t0);
            unsigned fx = el ? (unsigned)((i * 600UL) / el) : 0;
            woz_render_backend(be, &st, fx);
            if (ascii) emit_ascii(); else emit_diff();
            woz_advance(&st);
        }
        done = frames;
        t1 = now_ticks();
        {
            uint32_t el = (uint32_t)(t1 - t0);
            unsigned fx = el ? (unsigned)((done * 600UL) / el) : 0;
            char line[96]; char *p = line;
            const char *a = "WOZCUBE_DONE frames=";
            while (*a) *p++ = *a++;
            fmt_u32(p, done); p += strlen(p);
            a = " ticks="; while (*a) *p++ = *a++;
            fmt_u32(p, el); p += strlen(p);
            a = " fps="; while (*a) *p++ = *a++;
            fmt_u32(p, fx / 10u); p += strlen(p);
            *p++ = '.'; *p++ = (char)('0' + (fx % 10u));
            *p++ = '\n'; *p = '\0';
            (void)put_str(line);
        }
        if (be->shutdown) be->shutdown();
        return 0;
    }

    /* Interactive: raw tty if available, restore on every exit path. */
    {
        struct termios orig, raw;
        int tty = tcgetattr(0, &orig) == 0;
        int paused = 0;
        if (tty) {
            raw = orig;
            raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
            (void)tcsetattr(0, TCSANOW, &raw);
            (void)put_str("\033[?25l\033[H\033[2J");
        }
        for (;;) {
            int c;
            uint32_t el = (uint32_t)(now_ticks() - t0);
            unsigned fx = el ? (unsigned)((st.frame * 600UL) / el) : 0;
            unsigned delay = paused ? 30u : (12u / st.step + 1u);
            woz_render_backend(be, &st, fx);
            if (ascii) emit_ascii(); else emit_diff();
            if (!tty) break; /* not a tty: one frame, exit cleanly */
            c = wait_key(delay);
            if (c == 'q' || c == 'Q' || c == 27) break;
            if (c == ' ') { paused = !paused; if (!paused) woz_advance(&st); }
            else if (c == '+' && st.step < 16) st.step++;
            else if (c == '-' && st.step > 1) st.step--;
            else if (c == 'a' || c == 'A') st.axes = !st.axes;
            else if (c == 'r' || c == 'R') { woz_reset(&st); t0 = now_ticks(); }
            else if (!paused) woz_advance(&st);
        }
        if (tty) {
            (void)tcsetattr(0, TCSANOW, &orig);
            (void)put_str("\033[?25h\n");
        }
        if (be->shutdown) be->shutdown();
        return 0;
    }
}
