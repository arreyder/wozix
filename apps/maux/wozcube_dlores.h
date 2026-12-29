/* wozcube_dlores.h -- shared shadow-buffered Lo-Res / Double Lo-Res backend
 * #2/#3 behind the #70 WozGL facade (A2-4142, gh#93).  The existing
 * wozcube_lores.h API stays for the historical Lo-Res tests; shipped
 * wozcube selects the compact unified callbacks below for both backends.
 *
 * Shadow layout: woz_ascii_lores_shared union (0 extra BSS).  Lo-Res uses
 * the first 800 B (fb); Double Lo-Res uses dlores.aux[800] +
 * dlores.main_fb[800] with dlores_raw[1600] for whole-shadow clears.
 * (1,600 B <= 1,944 B).  begin() clears the shadow with IRQs enabled; edges
 * and vertices draw with 8-bit Bresenham into the shadow; end() blits Main
 * through RAMWRT ($C004/$C005) and Aux Bank 0 through the SEI-bracketed
 * Main-page-1 bank-0 copy helper (never 80STORE+TXTPAGE2: under Wozix the
 * process runs in a nonzero RamWorks bank $C073).  HUD rows 20..23 use
 * 40-col Main for Lo-Res and interleaved 80-col Aux/Main for Double Lo-Res.
 */
#ifndef MAUX_WOZCUBE_DLORES_H
#define MAUX_WOZCUBE_DLORES_H

#include <stdint.h>
#include <signal.h>
#include <string.h>
#include "wozcube_geom.h"
#include "wozcube_ascii.h"
#include "wozcube_lores.h"
#include "woz_dlores.h"

#define WOZ_DLORES_HUD_LINES 4

/* A2-4229: unified lores/dlores color backend is cold on guest LC builds
 * relative to the ascii render loop; park it in .lc.text. Shared guard:
 * first includer defines WOZCUBE_LC (see woz_fpga.h for the same block). */
#ifndef WOZCUBE_LC
#if defined(WOZCUBE_USE_LC) && (defined(__mos__) || defined(__CC65__))
#define WOZCUBE_LC __attribute__((noinline, section(".lc.text")))
#else
#define WOZCUBE_LC
#endif
#endif

#if defined(__mos__)
#define WOZCUBE_DLORES_AUX_PAGE  ((uint8_t *)0x0400u)
#define WOZCUBE_DLORES_MAIN_PAGE ((uint8_t *)0x0400u)
#else
#define WOZCUBE_DLORES_AUX_PAGE  (woz_dlores_host_aux)
#define WOZCUBE_DLORES_MAIN_PAGE (woz_dlores_host_main)
#endif

WOZ_LORES_INLINE int wozcube_color_is_dbl(void)
{
    return g_lores == 2;
}

static WOZCUBE_LC void wozcube_color_fill(uint8_t fill, uint8_t dbl)
{
#if defined(__mos__)
    uint8_t *p = dbl ? woz_dlores_raw : woz_lores_fb;
    uint8_t rows = dbl ? 40u : 20u;
    uint8_t r, x;
    for (r = 0; r < rows; ++r) {
        for (x = 0; x < 40u; ++x)
            p[x] = fill;
        p += 40;
    }
#else
    if (dbl)
        memset(woz_dlores_raw, fill, sizeof woz_dlores_raw);
    else
        memset(woz_lores_fb, fill, sizeof woz_lores_fb);
#endif
}

static WOZCUBE_LC int wozcube_color_init(void)
{
    uint8_t dbl = (uint8_t)(g_lores == 2);
    woz_lores_stop_flag = 0;
#if defined(__mos__)
    if (!woz_lores_stdout_is_local_console())
        return -1;
#endif
    if (wozcube_lores_install_signals() != 0)
        return -1;
#if defined(__mos__)
    if (dbl)
        woz_dlores_enter(&woz_lores_saved);
    else
        woz_lores_enter(&woz_lores_saved);
    woz_lores_active = 1u;
#else
    if (dbl)
        woz_dlores_host_init_pages();
    else
        woz_lores_host_init_page();
#endif
    return 0;
}

static WOZCUBE_LC void wozcube_color_begin(void)
{
    uint8_t dbl = (uint8_t)wozcube_color_is_dbl();
    wozcube_color_fill(0u, dbl);
}

static WOZCUBE_LC void wozcube_color_plot(uint8_t x, uint8_t y, uint8_t color,
                               uint8_t dbl)
{
    uint8_t *p;
    uint8_t c = (uint8_t)(color & 0x0Fu);
    uint8_t r = (uint8_t)(y >> 1);

    if (y >= 40u || x >= (dbl ? 80u : 40u))
        return;
    if (dbl) {
        if (x & 1u) {
            p = woz_dlores_main + fb_row_off[r] + (x >> 1);
        } else {
            p = woz_dlores_aux + fb_row_off[r] + (x >> 1);
            c = woz_dlores_aux_color[c];
        }
    } else {
        p = woz_lores_fb + fb_row_off[r] + x;
    }
    if (y & 1u)
        *p = (uint8_t)((*p & 0x0Fu) | (uint8_t)(c << 4));
    else
        *p = (uint8_t)((*p & 0xF0u) | c);
}

static WOZCUBE_LC void wozcube_color_draw_edge(int16_t x0, int16_t y0, int16_t x1,
                                    int16_t y1, uint8_t depth)
{
    /* Coordinates, differences, error and step counters fit 8 bits for
     * both 40x40 Lo-Res and 80x40 Double Lo-Res (exhaustive 80x40 range:
     * err -57..117).  Only Double Lo-Res e2 = err*2 needs int16_t (+-158
     * at dx=79); Lo-Res keeps the exact 8-bit inner loop and direct shadow
     * plot so switching --backend lores to this unified backend stays
     * within the <= +10% 65C02 raster gate without 16-bit overhead. */
    uint8_t color = wozcube_lores_edge_color(depth);

    if (!wozcube_color_is_dbl()) {
        int8_t x = (int8_t)x0, y = (int8_t)y0, dx, dy, sx, sy, err, e2;
        uint8_t steps;

        dx = (int8_t)(x1 - x0); if (dx < 0) dx = (int8_t)(-dx);
        dy = (int8_t)(y1 - y0); if (dy < 0) dy = (int8_t)(-dy);
        sx = x0 < x1 ? 1 : -1;
        sy = y0 < y1 ? 1 : -1;
        err = (int8_t)(dx - dy);
        steps = (uint8_t)(dx > dy ? dx : dy);
        for (;;) {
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
    } else {
        int8_t x = (int8_t)x0, y = (int8_t)y0, dx, dy, sx, sy, err;
        uint8_t steps;
        int16_t e2;

        dx = (int8_t)(x1 - x0); if (dx < 0) dx = (int8_t)(-dx);
        dy = (int8_t)(y1 - y0); if (dy < 0) dy = (int8_t)(-dy);
        sx = x0 < x1 ? 1 : -1;
        sy = y0 < y1 ? 1 : -1;
        err = (int8_t)(dx - dy);
        steps = (uint8_t)(dx > dy ? dx : dy);
        for (;;) {
            wozcube_color_plot((uint8_t)x, (uint8_t)y, color, 1u);
            if (steps == 0u)
                break;
            --steps;
            e2 = (int16_t)(err * 2);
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
}

static WOZCUBE_LC void wozcube_color_draw_vertex(int16_t x, int16_t y, uint8_t depth)
{
    wozcube_color_plot((uint8_t)x, (uint8_t)y,
                       wozcube_lores_vertex_color(depth),
                       (uint8_t)wozcube_color_is_dbl());
}

static WOZCUBE_LC void wozcube_color_set_hud(const char *text)
{
    const char *p = text ? text : "";
    uint8_t dbl = (uint8_t)wozcube_color_is_dbl();
    int lim = dbl ? WOZ_DLORES_HUD_COLS : WOZ_LORES_HUD_COLS;
    int row;

    for (row = 0; row < WOZ_DLORES_HUD_LINES; ++row) {
        char line[WOZ_DLORES_HUD_COLS + 1];
        int n = 0;
        while (*p && *p != '\n') {
            if (n < lim)
                line[n++] = *p;
            ++p;
        }
        line[n] = '\0';
        if (dbl)
            woz_dlores_hud_row(WOZCUBE_DLORES_AUX_PAGE,
                               WOZCUBE_DLORES_MAIN_PAGE, row, line);
        else
            woz_lores_hud_row(WOZCUBE_LORES_PAGE, row, line);
        if (*p)
            ++p;
        else
            p = "";
    }
}

static WOZCUBE_LC int wozcube_color_end(void)
{
    if (wozcube_color_is_dbl())
        woz_dlores_blit(WOZCUBE_DLORES_AUX_PAGE, WOZCUBE_DLORES_MAIN_PAGE,
                        woz_dlores_aux, woz_dlores_main);
    else
        woz_lores_blit(WOZCUBE_LORES_PAGE, woz_lores_fb);
    return 0;
}

static WOZCUBE_LC void wozcube_color_shutdown(void)
{
    uint8_t dbl = (uint8_t)wozcube_color_is_dbl();
#if defined(__mos__)
    if (woz_lores_active) {
        wozcube_color_fill(0xA0u, dbl);
        if (dbl) {
            uint8_t row;
            woz_dlores_blit(WOZCUBE_DLORES_AUX_PAGE,
                            WOZCUBE_DLORES_MAIN_PAGE,
                            woz_dlores_aux, woz_dlores_main);
            for (row = 0; row < WOZ_DLORES_HUD_LINES; ++row)
                woz_dlores_hud_row(WOZCUBE_DLORES_AUX_PAGE,
                                   WOZCUBE_DLORES_MAIN_PAGE, row, "");
            woz_dlores_leave(&woz_lores_saved);
        } else {
            woz_lores_blit(WOZCUBE_LORES_PAGE, woz_lores_fb);
            wozcube_color_set_hud("");
            woz_lores_leave(&woz_lores_saved);
        }
        woz_lores_active = 0u;
    }
#else
    if (dbl) {
        wozcube_color_fill(0xA0u, dbl);
        woz_dlores_blit(WOZCUBE_DLORES_AUX_PAGE, WOZCUBE_DLORES_MAIN_PAGE,
                        woz_dlores_aux, woz_dlores_main);
        {
            uint8_t row;
            for (row = 0; row < WOZ_DLORES_HUD_LINES; ++row)
                woz_dlores_hud_row(WOZCUBE_DLORES_AUX_PAGE,
                                   WOZCUBE_DLORES_MAIN_PAGE, row, "");
        }
    } else {
        wozcube_color_fill(0xA0u, dbl);
        woz_lores_blit(WOZCUBE_LORES_PAGE, woz_lores_fb);
        wozcube_color_set_hud("");
    }
#endif
    wozcube_lores_restore_signals();
}

#define WOZCUBE_LORES_FAST_BACKEND_INIT \
    { "lores", WOZ_LORES_COLS, WOZ_LORES_ROWS, 1, 1, \
      wozcube_color_init, wozcube_color_begin, wozcube_color_draw_edge, \
      wozcube_color_draw_vertex, wozcube_color_set_hud, wozcube_color_end, \
      wozcube_color_shutdown }
static const woz_backend_t woz_lores_fast_backend =
    WOZCUBE_LORES_FAST_BACKEND_INIT;

static const woz_backend_t woz_dlores_backend = {
    "dlores", WOZ_DLORES_COLS, WOZ_DLORES_ROWS, 1, 1,
    wozcube_color_init, wozcube_color_begin, wozcube_color_draw_edge,
    wozcube_color_draw_vertex, wozcube_color_set_hud, wozcube_color_end,
    wozcube_color_shutdown
};

#endif /* MAUX_WOZCUBE_DLORES_H */
