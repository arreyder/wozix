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
 * Shadow-buffered double buffering (A2-4132, 0 extra BSS bytes):
 *  - the 800-byte 20x40 shadow framebuffer aliases woz_ascii_buf through
 *    woz_ascii_lores_shared (wozcube_ascii.h); the ASCII and Lo-Res
 *    backends are mutually exclusive, so the union adds 0 BSS bytes.
 *  - begin() clears the 800-byte shadow (memset-equivalent zero loop on
 *    65C02; host memset) while the previous Main page-1 frame stays visible;
 *    draw_edge()/draw_vertex() write the
 *    shadow directly with an 8-bit int8_t Bresenham and fb_row_off[20],
 *    with zero 80STORE/SEI per pixel; end() blits all 20 rows to Main
 *    page 1 with one 80STORE bracket per row (20 flips, no screen holes,
 *    no mid-frame clear flicker).
 *
 * Host (no __mos__):
 *  - backed by static uint8_t woz_lores_host_page[1024], initialized by
 *    init() with the 64 screen-hole sentinel bytes (0xA5 ^ page_offset);
 *    begin() clears the shared shadow, edges/vertices use the depth-shaded
 *    16-color palette directly in the shadow, end() blits the shadow into
 *    host page rows 0..19, and set_hud() writes up to 4 newline-separated
 *    HUD rows into rows 20..23.
 *  - deterministic `wozcube --backend lores --frames N` never touches a
 *    real terminal.
 */
#ifndef MAUX_WOZCUBE_LORES_H
#define MAUX_WOZCUBE_LORES_H

#include <stdint.h>
#include <signal.h>
#include <string.h>

#include "wozcube_geom.h"
#include "wozcube_ascii.h"
#include "woz_lores.h"

#define WOZ_LORES_COLS 40
#define WOZ_LORES_ROWS 40
#define WOZ_LORES_HUD_LINES 4
#define WOZ_LORES_HUD_COLS 40
#define WOZ_LORES_HOLE_BASE 0x078
#define WOZ_LORES_HOLE_BLOCKS 8
#define WOZ_LORES_HOLE_BYTES 8
#define WOZ_LORES_FB_BYTES 800

/* Shadow framebuffer byte offset for each 20-row graphics pair (row*40).
 * Replaces multiply/woz_lores_row_off during shadow drawing. */
static const uint16_t fb_row_off[20] = {
    0u, 40u, 80u, 120u, 160u, 200u, 240u, 280u, 320u, 360u,
    400u, 440u, 480u, 520u, 560u, 600u, 640u, 680u, 720u, 760u
};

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

static const uint8_t wozcube_lores_edge_colors[4] = {
    2u, 14u, 15u, 2u   /* far dark blue, mid aqua, near white */
};

WOZ_LORES_INLINE uint8_t wozcube_lores_edge_color(uint8_t depth)
{
    return wozcube_lores_edge_colors[depth & 3u];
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
    /* Clear only the 800-byte shadow: the previous completed frame stays
     * on Main page 1 until end() blits, with IRQs 100% enabled.  On
     * 65C02 an explicit 8-bit pointer loop implements memset(fb,0,800)
     * at 11,157 cycles (LLVM-MOS __memset's 16-bit bump loop costs
     * 21,908 cycles); host builds use memset directly. */
#if defined(__mos__)
    {
        uint8_t *p = woz_lores_fb;
        uint8_t r, x;
        for (r = 0; r < 20u; ++r) {
            for (x = 0; x < 40u; ++x)
                p[x] = 0u;
            p += 40;
        }
    }
#else
    memset(woz_lores_fb, 0, WOZ_LORES_FB_BYTES);
#endif
}

WOZ_LORES_INLINE void wozcube_lores_fb_plot(uint8_t x, uint8_t y,
                                            uint8_t color)
{
    uint8_t *p = woz_lores_fb + fb_row_off[y >> 1] + x;
    uint8_t c = (uint8_t)(color & 0x0Fu);

    if (y & 1u)
        *p = (uint8_t)((*p & 0x0Fu) | (uint8_t)(c << 4));
    else
        *p = (uint8_t)((*p & 0xF0u) | c);
}

static void wozcube_lores_draw_edge(int16_t x0, int16_t y0, int16_t x1,
                                    int16_t y1, uint8_t depth)
{
    int8_t x = (int8_t)x0, y = (int8_t)y0;
    int8_t dx, dy, sx, sy, err;
    uint8_t color = wozcube_lores_edge_color(depth);
    uint8_t steps;

    /* WozGL's geometry providers clamp projected endpoints into the
     * 40x40 viewport.  The shadow nibble update matches woz_lores_plot()
     * bit-for-bit, with no multiply, no woz_lores_row_off, and no
     * 80STORE/SEI per pixel. */
    dx = (int8_t)(x1 - x0); if (dx < 0) dx = (int8_t)(-dx);
    dy = (int8_t)(y1 - y0); if (dy < 0) dy = (int8_t)(-dy);
    sx = x0 < x1 ? 1 : -1;
    sy = y0 < y1 ? 1 : -1;
    err = (int8_t)(dx - dy);
    steps = (uint8_t)(dx > dy ? dx : dy);
    for (;;) {
        int8_t e2;
        wozcube_lores_fb_plot((uint8_t)x, (uint8_t)y, color);
        if (steps == 0u)
            break;
        --steps;
        e2 = (int8_t)(err * 2);
        if (e2 > -dy) {
            err = (int8_t)(err - dy);
            x = (int8_t)(x + sx);
        }
        if (e2 < dx) {
            err = (int8_t)(err + dx);
            y = (int8_t)(y + sy);
        }
    }
}

static void wozcube_lores_draw_vertex(int16_t x, int16_t y, uint8_t depth)
{
    wozcube_lores_fb_plot((uint8_t)x, (uint8_t)y,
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
    /* Present the completed shadow frame; 20 row-bracketed 40-byte copies
     * on 65C02, direct copies on HOST (64 screen holes stay untouched). */
    woz_lores_blit(WOZCUBE_LORES_PAGE, woz_lores_fb);
    return 0;
}

static void wozcube_lores_shutdown(void)
{
#if defined(__mos__)
    if (woz_lores_active) {
        /* Clear all 24 Main text rows to 0xA0 before leaving: graphics
         * rows 0..19 via the 80STORE-bracketed blit from a blank shadow,
         * HUD rows 20..23 via the HUD writer. */
        memset(woz_lores_fb, 0xA0u, WOZ_LORES_FB_BYTES);
        woz_lores_blit((uint8_t *)0x0400u, woz_lores_fb);
        wozcube_lores_set_hud("");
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
