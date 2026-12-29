/* wozcube_lores.h -- backend #2: Wozix 40x40 16-color Mixed-Mode Lo-Res
 * behind the exact #70 WozGL facade (woz_backend_t), A2-4127 (gh#93).
 *
 * Viewport: 40x40 Lo-Res pixels (1:1 aspect), Apple //e page 1
 * ($0400-$07FF), with 4 lines of live telemetry HUD in rows 20..23.
 * 0 kernel bytes: reads/writes only the direct page-1 bytes through
 * woz_lores.h, which never touches the 64 screen-hole bytes.
 *
 * Guest (65C02, lowercase __mos__):
 *  - init() requires SYS_FDSTAT fd 1 kind 0x80..0x83 (local Apple IIe
 *    console); it fails closed with -1 before touching any $C0xx switch.
 *    wozcube.c prints a stderr error and exits 3 on that failure.
 *  - installs SIGINT/SIGTERM/SIGHUP handlers (stop flag) before entering
 *    mixed-mode Lo-Res and restores the saved screen softswitches through
 *    woz_lores_leave() from shutdown() on every normal/error/quit path.
 *  - no ANSI/text is written while graphics mode owns the display.
 *
 * Host (no __mos__):
 *  - backed by static uint8_t woz_lores_host_page[1024], initialized by
 *    init() with the 64 screen-hole sentinel bytes (0xA5 ^ page_offset);
 *    begin() clears graphics rows 0..19 to black, edges/vertices use the
 *    depth-shaded 16-color palette below, and set_hud() writes up to 4
 *    newline-separated HUD rows into rows 20..23.
 *  - deterministic `wozcube --backend lores --frames N` never touches a
 *    real terminal.
 */
#ifndef MAUX_WOZCUBE_LORES_H
#define MAUX_WOZCUBE_LORES_H

#include <stdint.h>
#include <signal.h>

#include "wozcube_geom.h"
#include "woz_lores.h"

#define WOZ_LORES_COLS 40
#define WOZ_LORES_ROWS 40
#define WOZ_LORES_HUD_LINES 4
#define WOZ_LORES_HUD_COLS 40
#define WOZ_LORES_HOLE_BASE 0x078
#define WOZ_LORES_HOLE_BLOCKS 8
#define WOZ_LORES_HOLE_BYTES 8

#if !defined(__mos__)
/* Host page-1 backing store (visible to host tests in the same TU). */
static uint8_t woz_lores_host_page[1024];

WOZ_LORES_INLINE int woz_lores_host_hole_offset(int block, int i)
{
    return WOZ_LORES_HOLE_BASE + block * 0x80 + i;
}

WOZ_LORES_INLINE uint8_t woz_lores_host_hole_sentinel(int off)
{
    return (uint8_t)(0xA5u ^ (uint8_t)off);
}

WOZ_LORES_INLINE void woz_lores_host_init_page(void)
{
    int i, b, j;

    for (i = 0; i < 1024; ++i)
        woz_lores_host_page[i] = 0u;
    for (b = 0; b < WOZ_LORES_HOLE_BLOCKS; ++b) {
        for (j = 0; j < WOZ_LORES_HOLE_BYTES; ++j) {
            int off = woz_lores_host_hole_offset(b, j);
            woz_lores_host_page[off] = woz_lores_host_hole_sentinel(off);
        }
    }
}

WOZ_LORES_INLINE int woz_lores_host_holes_intact(void)
{
    int b, j;

    for (b = 0; b < WOZ_LORES_HOLE_BLOCKS; ++b) {
        for (j = 0; j < WOZ_LORES_HOLE_BYTES; ++j) {
            int off = woz_lores_host_hole_offset(b, j);
            if (woz_lores_host_page[off] != woz_lores_host_hole_sentinel(off))
                return 0;
        }
    }
    return 1;
}
#endif

#if defined(__mos__)
#define WOZCUBE_LORES_PAGE ((uint8_t *)0x0400u)
#else
#define WOZCUBE_LORES_PAGE (woz_lores_host_page)
#endif

typedef void (*wozcube_lores_sighandler_t)(int);

static volatile sig_atomic_t woz_lores_stop_flag;
static uint8_t woz_lores_signals_installed;
#if defined(__mos__)
static uint8_t woz_lores_active;
static woz_lores_saved_t woz_lores_saved;
#endif
static wozcube_lores_sighandler_t woz_lores_old_int;
static wozcube_lores_sighandler_t woz_lores_old_term;
static wozcube_lores_sighandler_t woz_lores_old_hup;

static void wozcube_lores_on_signal(int sig)
{
    (void)sig;
    woz_lores_stop_flag = 1;
}

static int wozcube_lores_install_signals(void)
{
    woz_lores_old_int = signal(SIGINT, wozcube_lores_on_signal);
    woz_lores_old_term = signal(SIGTERM, wozcube_lores_on_signal);
    woz_lores_old_hup = signal(SIGHUP, wozcube_lores_on_signal);
    if (woz_lores_old_int == SIG_ERR || woz_lores_old_term == SIG_ERR ||
        woz_lores_old_hup == SIG_ERR)
        return -1;
    woz_lores_signals_installed = 1;
    return 0;
}

static void wozcube_lores_restore_signals(void)
{
    if (!woz_lores_signals_installed)
        return;
    (void)signal(SIGINT, woz_lores_old_int);
    (void)signal(SIGTERM, woz_lores_old_term);
    (void)signal(SIGHUP, woz_lores_old_hup);
    woz_lores_signals_installed = 0;
}

static uint8_t wozcube_lores_edge_color(uint8_t depth)
{
    if (depth == 2u)
        return 15u;   /* near: white */
    if (depth == 1u)
        return 14u;   /* mid: aqua/light blue */
    return 2u;        /* far: dark blue */
}

static uint8_t wozcube_lores_vertex_color(uint8_t depth)
{
    return depth == 2u ? 15u : 13u;  /* near white; far/mid bright yellow */
}

static int wozcube_lores_init(void)
{
    woz_lores_stop_flag = 0;
#if defined(__mos__)
    if (!woz_lores_stdout_is_local_console())
        return -1;
#endif
    if (wozcube_lores_install_signals() != 0)
        return -1;
#if defined(__mos__)
    woz_lores_enter(&woz_lores_saved);
    woz_lores_active = 1u;
#else
    woz_lores_host_init_page();
#endif
    return 0;
}

static void wozcube_lores_begin(void)
{
    woz_lores_clear(WOZCUBE_LORES_PAGE, 0u);
}

static void wozcube_lores_draw_edge(int16_t x0, int16_t y0, int16_t x1,
                                    int16_t y1, uint8_t depth)
{
    int x = x0, y = y0, xx = x1, yy = y1;
    int dx, dy, sx, sy, err;
    uint8_t color = wozcube_lores_edge_color(depth);

    /* WozGL's geometry providers clamp projected endpoints into the
     * 40x40 viewport.  Each pixel goes through woz_lores_plot(), keeping
     * the engine's screen-hole invariant and nibble layout; out-of-range
     * pixels from a direct test call are clipped by plot(). */
    dx = xx - x; if (dx < 0) dx = -dx;
    dy = yy - y; if (dy < 0) dy = -dy;
    sx = x < xx ? 1 : -1;
    sy = y < yy ? 1 : -1;
    err = dx - dy;
    for (;;) {
        int e2;
        woz_lores_plot(WOZCUBE_LORES_PAGE, x, y, color);
        if (x == xx && y == yy)
            break;
        e2 = err * 2;
        if (e2 > -dy) { err -= dy; x += sx; }
        if (e2 < dx) { err += dx; y += sy; }
    }
}

static void wozcube_lores_draw_vertex(int16_t x, int16_t y, uint8_t depth)
{
    woz_lores_plot(WOZCUBE_LORES_PAGE, (int)x, (int)y,
                   wozcube_lores_vertex_color(depth));
}

/* set_hud() receives up to 4 newline-separated HUD lines.  Each line is
 * copied into its 40-column text row (rows 20..23) with high-bit text and
 * 0xA0 padding; missing trailing lines are padded blank. */
static void wozcube_lores_set_hud(const char *text)
{
    const char *p = text ? text : "";
    int row = 0;

    while (row < WOZ_LORES_HUD_LINES) {
        char line[WOZ_LORES_HUD_COLS + 1];
        int n = 0;
        while (*p && *p != '\n') {
            if (n < WOZ_LORES_HUD_COLS)
                line[n++] = *p;
            ++p;
        }
        line[n] = '\0';
        woz_lores_hud_row(WOZCUBE_LORES_PAGE, row, line);
        ++row;
        if (*p)
            ++p;
        else
            p = "";
    }
}

static int wozcube_lores_end(void)
{
    return 0;
}

static void wozcube_lores_shutdown(void)
{
#if defined(__mos__)
    if (woz_lores_active) {
        woz_lores_fill_rows((uint8_t *)0x0400u, 24, 0xA0u);
        woz_lores_leave(&woz_lores_saved);
        woz_lores_active = 0u;
    }
#endif
    wozcube_lores_restore_signals();
}

WOZ_LORES_INLINE int wozcube_lores_stop_requested(void)
{
    return woz_lores_stop_flag != 0;
}

WOZ_LORES_INLINE void wozcube_lores_service_signals(void)
{
#if defined(__mos__)
    (void)maux_sigdispatch();
#endif
}

static const woz_backend_t woz_lores_backend = {
    "lores", WOZ_LORES_COLS, WOZ_LORES_ROWS, 1, 1,
    wozcube_lores_init, wozcube_lores_begin, wozcube_lores_draw_edge,
    wozcube_lores_draw_vertex, wozcube_lores_set_hud, wozcube_lores_end,
    wozcube_lores_shutdown
};
#define wozcube_lores_backend woz_lores_backend

#endif /* MAUX_WOZCUBE_LORES_H */
