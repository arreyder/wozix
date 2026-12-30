/* woz_hgr_fast.h -- Clean-room CPU-only fast HGR line + per-page bounding-box
 * clear for Apple //e 280x192 Hi-Res (A2-4312, gh#110/gh#118).
 *
 * Written from scratch alongside woz_hgr.h (NOT modifying woz_hgr.h, keeping
 * zero conflict with A2-4307).  Every routine writes only the 7,680 visible
 * bytes of a caller-owned 8,192-byte page buffer through woz_hgr_row_off[];
 * the 512 screen-hole bytes are never touched.
 *
 * Pixel parity contract: woz_hgr_line_fast()/woz_hgr_line_fast_ex() keep the
 * exact Bresenham stepping semantics of woz_hgr_line()/woz_hgr_line_ex()
 * (same dx/dy/sx/sy/err initialization and step order, no endpoint
 * normalization), so every pixel bit is identical in all 8 octants,
 * including reversed endpoints, zero-length, clipped and out-of-viewport
 * lines.  The only savings are incremental byte-column/bit-mask tracking
 * (zero x/7 or x%7 inside the pixel loop), a row pointer updated only when
 * y steps, and dedicated horizontal/vertical/full-in-bounds loops.
 *
 * Bounding-box tracker: woz_hgr_bbox_t is a 4-byte [min_xb, max_xb, min_y,
 * max_y] dirty rectangle per HGR page (byte columns 0..39, rows 0..191).
 * Keep one box per page (Page 1/Page 2) so double-buffered N-2 frame clears
 * erase only the prior frame drawn on THAT page.  woz_hgr_clear_bbox()
 * clears just that rectangle; woz_hgr_clear_visible_fast() is the cold/full
 * visible-only clear.  An empty box (min_y > max_y) means the page has
 * nothing to erase.
 */
#ifndef MAUX_WOZ_HGR_FAST_H
#define MAUX_WOZ_HGR_FAST_H

#include <stdint.h>
#include "woz_hgr.h"

/* 4-byte per-page dirty bounding box (byte columns 0..39, rows 0..191).
 * Empty state: min_xb=0xFF,max_xb=0,min_y=0xFF,max_y=0 (min > max). */
typedef struct {
    uint8_t min_xb;
    uint8_t max_xb;
    uint8_t min_y;
    uint8_t max_y;
} woz_hgr_bbox_t;

WOZ_HGR_INLINE void woz_hgr_bbox_reset(woz_hgr_bbox_t *box)
{
    if (!box)
        return;
    box->min_xb = 0xFFu;
    box->max_xb = 0u;
    box->min_y = 0xFFu;
    box->max_y = 0u;
}

WOZ_HGR_INLINE int woz_hgr_bbox_is_empty(const woz_hgr_bbox_t *box)
{
    if (!box)
        return 1;
    return box->min_y > box->max_y || box->min_xb > box->max_xb;
}

/* Grow box to cover pixel span [xlo..xhi] x [ylo..yhi]; endpoints may be
 * reversed and/or outside the 280x192 viewport (clipped conservatively). */
WOZ_HGR_INLINE void woz_hgr_bbox_add_span(woz_hgr_bbox_t *box,
                                          int xlo, int xhi, int ylo, int yhi)
{
    uint8_t xb0, xb1, y0, y1;

    if (!box)
        return;
    if (xlo > xhi) {
        int t = xlo;
        xlo = xhi;
        xhi = t;
    }
    if (ylo > yhi) {
        int t = ylo;
        ylo = yhi;
        yhi = t;
    }
    if (xhi < 0 || xlo >= (int)WOZ_HGR_PIXELS_X ||
        yhi < 0 || ylo >= (int)WOZ_HGR_ROWS)
        return;
    if (xlo < 0)
        xlo = 0;
    if (xhi >= (int)WOZ_HGR_PIXELS_X)
        xhi = (int)WOZ_HGR_PIXELS_X - 1;
    if (ylo < 0)
        ylo = 0;
    if (yhi >= (int)WOZ_HGR_ROWS)
        yhi = (int)WOZ_HGR_ROWS - 1;
    xb0 = woz_hgr_x_byte[xlo];
    xb1 = woz_hgr_x_byte[xhi];
    y0 = (uint8_t)ylo;
    y1 = (uint8_t)yhi;
    if (box->min_y > box->max_y) {
        box->min_xb = xb0;
        box->max_xb = xb1;
        box->min_y = y0;
        box->max_y = y1;
    } else {
        if (xb0 < box->min_xb)
            box->min_xb = xb0;
        if (xb1 > box->max_xb)
            box->max_xb = xb1;
        if (y0 < box->min_y)
            box->min_y = y0;
        if (y1 > box->max_y)
            box->max_y = y1;
    }
}

WOZ_HGR_INLINE void woz_hgr_bbox_add_point(woz_hgr_bbox_t *box, int x, int y)
{
    if (!box || x < 0 || x >= (int)WOZ_HGR_PIXELS_X ||
        y < 0 || y >= (int)WOZ_HGR_ROWS)
        return;
    woz_hgr_bbox_add_span(box, x, x, y, y);
}

/* Clear ONLY the visible bytes inside box; never touches hole bytes. */
WOZ_HGR_INLINE void woz_hgr_clear_bbox(uint8_t *page_buf,
                                       const woz_hgr_bbox_t *box)
{
    int x0, x1, y0, y1, y, x;

    if (!page_buf || !box)
        return;
    if (box->min_y > box->max_y || box->min_xb > box->max_xb)
        return;
    x0 = (int)box->min_xb;
    x1 = (int)box->max_xb;
    y0 = (int)box->min_y;
    y1 = (int)box->max_y;
    if (x1 >= (int)WOZ_HGR_ROW_BYTES)
        x1 = (int)WOZ_HGR_ROW_BYTES - 1;
    if (y1 >= (int)WOZ_HGR_ROWS)
        y1 = (int)WOZ_HGR_ROWS - 1;
    for (y = y0; y <= y1; ++y) {
        uint8_t *row = page_buf + woz_hgr_row_off[y];
        for (x = x0; x <= x1; ++x)
            row[x] = 0u;
    }
}

/* Cold/full frame clear: all 7,680 visible bytes zeroed, 512 holes intact. */
WOZ_HGR_INLINE void woz_hgr_clear_visible_fast(uint8_t *page_buf)
{
    int y, x;

    if (!page_buf)
        return;
    for (y = 0; y < (int)WOZ_HGR_ROWS; ++y) {
        uint8_t *row = page_buf + woz_hgr_row_off[y];
        x = (int)WOZ_HGR_ROW_BYTES;
        do {
            *row++ = 0u;
        } while (--x != 0);
    }
}

/* Incremental 65C02-friendly ON/KEEP Bresenham line, bit-for-bit identical
 * to woz_hgr_line().  Optionally grows *box (may be NULL) by the conservative
 * clipped pixel extent of the line. */
WOZ_HGR_INLINE void woz_hgr_line_fast(uint8_t *page, int x0, int y0,
                                      int x1, int y1, woz_hgr_bbox_t *box)
{
    int dx, dy, sx, sy, err, q;
    uint8_t mask;
    uint8_t *row;

    if (!page)
        return;
    if (x0 < -1024 || x0 > 1303 || x1 < -1024 || x1 > 1303 ||
        y0 < -1024 || y0 > 1215 || y1 < -1024 || y1 > 1215)
        return;
    if (box)
        woz_hgr_bbox_add_span(box, x0, x1, y0, y1);

    /* Vertical fast path. */
    if (x0 == x1) {
        int cy0, cy1;

        if (x0 < 0 || x0 >= (int)WOZ_HGR_PIXELS_X)
            return;
        cy0 = y0 < y1 ? y0 : y1;
        cy1 = y0 < y1 ? y1 : y0;
        if (cy1 < 0 || cy0 >= (int)WOZ_HGR_ROWS)
            return;
        if (cy0 < 0)
            cy0 = 0;
        if (cy1 >= (int)WOZ_HGR_ROWS)
            cy1 = (int)WOZ_HGR_ROWS - 1;
        q = (int)woz_hgr_x_byte[x0];
        mask = woz_hgr_x_bit[x0];
        for (y0 = cy0; y0 <= cy1; ++y0)
            page[woz_hgr_row_off[y0] + q] |= mask;
        return;
    }
    /* Horizontal fast path. */
    if (y0 == y1) {
        int cx0, cx1;

        if (y0 < 0 || y0 >= (int)WOZ_HGR_ROWS)
            return;
        cx0 = x0 < x1 ? x0 : x1;
        cx1 = x0 < x1 ? x1 : x0;
        if (cx1 < 0 || cx0 >= (int)WOZ_HGR_PIXELS_X)
            return;
        if (cx0 < 0)
            cx0 = 0;
        if (cx1 >= (int)WOZ_HGR_PIXELS_X)
            cx1 = (int)WOZ_HGR_PIXELS_X - 1;
        row = page + woz_hgr_row_off[y0];
        q = (int)woz_hgr_x_byte[cx0];
        mask = woz_hgr_x_bit[cx0];
        for (;;) {
            row[q] |= mask;
            if (cx0 == cx1)
                break;
            ++cx0;
            mask <<= 1;
            if (mask == 0x80u) {
                mask = 0x01u;
                ++q;
            }
        }
        return;
    }

    dx = x1 - x0;
    dy = y1 - y0;
    sx = dx < 0 ? -1 : 1;
    sy = dy < 0 ? -1 : 1;
    if (dx < 0)
        dx = -dx;
    if (dy < 0)
        dy = -dy;
    err = dx - dy;

    if ((unsigned)x0 < WOZ_HGR_PIXELS_X) {
        q = (int)woz_hgr_x_byte[x0];
        mask = woz_hgr_x_bit[x0];
    } else {
        int r = x0;
        q = 0;
        if (r < 0) {
            while (r < 0) {
                r += 7;
                --q;
            }
        } else {
            while (r >= 7) {
                r -= 7;
                ++q;
            }
        }
        mask = (uint8_t)(1u << r);
    }

    if ((unsigned)x0 < WOZ_HGR_PIXELS_X &&
        (unsigned)x1 < WOZ_HGR_PIXELS_X &&
        (unsigned)y0 < WOZ_HGR_ROWS &&
        (unsigned)y1 < WOZ_HGR_ROWS) {
        /* Fully in-bounds: row pointer stays valid, no per-pixel clipping. */
        row = page + woz_hgr_row_off[y0];
        for (;;) {
            row[q] |= mask;
            if (x0 == x1 && y0 == y1)
                break;
            {
                int e2 = err * 2;
                if (e2 > -dy) {
                    err -= dy;
                    x0 += sx;
                    if (sx > 0) {
                        mask <<= 1;
                        if (mask == 0x80u) {
                            mask = 0x01u;
                            ++q;
                        }
                    } else {
                        if (mask == 0x01u) {
                            mask = 0x40u;
                            --q;
                        } else {
                            mask >>= 1;
                        }
                    }
                }
                if (e2 < dx) {
                    err += dx;
                    y0 += sy;
                    row = page + woz_hgr_row_off[y0];
                }
            }
        }
        return;
    }

    /* Clipped/out-of-viewport endpoints: keep exact stepping, clip writes. */
    row = NULL;
    if ((unsigned)y0 < WOZ_HGR_ROWS)
        row = page + woz_hgr_row_off[y0];
    for (;;) {
        if (row && (unsigned)x0 < WOZ_HGR_PIXELS_X)
            row[q] |= mask;
        if (x0 == x1 && y0 == y1)
            break;
        {
            int e2 = err * 2;
            if (e2 > -dy) {
                err -= dy;
                x0 += sx;
                if (sx > 0) {
                    mask <<= 1;
                    if (mask == 0x80u) {
                        mask = 0x01u;
                        ++q;
                    }
                } else {
                    if (mask == 0x01u) {
                        mask = 0x40u;
                        --q;
                    } else {
                        mask >>= 1;
                    }
                }
            }
            if (e2 < dx) {
                err += dx;
                y0 += sy;
                if ((unsigned)y0 < WOZ_HGR_ROWS)
                    row = page + woz_hgr_row_off[y0];
                else
                    row = NULL;
            }
        }
    }
}

/* Write one plotted pixel bit with the woz_hgr_plot_ex(on, bit7) contract. */
WOZ_HGR_INLINE void woz_hgr_px_write(uint8_t *p, uint8_t mask, int on,
                                     uint8_t bit7)
{
    uint8_t b = *p;

    if (on)
        b = (uint8_t)(b | mask);
    else
        b = (uint8_t)(b & (uint8_t)~mask);
    if (bit7 == WOZ_HGR_BIT7_SET)
        b = (uint8_t)(b | 0x80u);
    else if (bit7 == WOZ_HGR_BIT7_CLEAR)
        b = (uint8_t)(b & 0x7Fu);
    *p = b;
}

/* General ON/erase + bit7 KEEP/SET/CLEAR parity variant of woz_hgr_line_fast.
 * Used by host parity tests; ON/KEEP delegates to woz_hgr_line_fast. */
WOZ_HGR_INLINE void woz_hgr_line_fast_ex(uint8_t *page, int x0, int y0,
                                         int x1, int y1, int on, uint8_t bit7,
                                         woz_hgr_bbox_t *box)
{
    int dx, dy, sx, sy, err, q;
    uint8_t mask;
    uint8_t *row;

    if (on && bit7 == WOZ_HGR_BIT7_KEEP) {
        woz_hgr_line_fast(page, x0, y0, x1, y1, box);
        return;
    }
    if (!page)
        return;
    if (x0 < -1024 || x0 > 1303 || x1 < -1024 || x1 > 1303 ||
        y0 < -1024 || y0 > 1215 || y1 < -1024 || y1 > 1215)
        return;
    if (box)
        woz_hgr_bbox_add_span(box, x0, x1, y0, y1);
    dx = x1 - x0;
    dy = y1 - y0;
    sx = dx < 0 ? -1 : 1;
    sy = dy < 0 ? -1 : 1;
    if (dx < 0)
        dx = -dx;
    if (dy < 0)
        dy = -dy;
    err = dx - dy;
    if ((unsigned)x0 < WOZ_HGR_PIXELS_X) {
        q = (int)woz_hgr_x_byte[x0];
        mask = woz_hgr_x_bit[x0];
    } else {
        int r = x0;
        q = 0;
        if (r < 0) {
            while (r < 0) {
                r += 7;
                --q;
            }
        } else {
            while (r >= 7) {
                r -= 7;
                ++q;
            }
        }
        mask = (uint8_t)(1u << r);
    }
    row = NULL;
    if ((unsigned)y0 < WOZ_HGR_ROWS)
        row = page + woz_hgr_row_off[y0];
    for (;;) {
        if (row && (unsigned)x0 < WOZ_HGR_PIXELS_X)
            woz_hgr_px_write(row + q, mask, on, bit7);
        if (x0 == x1 && y0 == y1)
            break;
        {
            int e2 = err * 2;
            if (e2 > -dy) {
                err -= dy;
                x0 += sx;
                if (sx > 0) {
                    mask <<= 1;
                    if (mask == 0x80u) {
                        mask = 0x01u;
                        ++q;
                    }
                } else {
                    if (mask == 0x01u) {
                        mask = 0x40u;
                        --q;
                    } else {
                        mask >>= 1;
                    }
                }
            }
            if (e2 < dx) {
                err += dx;
                y0 += sy;
                if ((unsigned)y0 < WOZ_HGR_ROWS)
                    row = page + woz_hgr_row_off[y0];
                else
                    row = NULL;
            }
        }
    }
}

#endif /* MAUX_WOZ_HGR_FAST_H */
