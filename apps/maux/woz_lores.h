/* woz_lores.h -- 0-kernel-byte Apple //e Mixed-Mode 16-color Lo-Res engine.
 *
 * A2-4117 (gh#93 Lane B / GH #93 Step 5): standalone, additive 40x40
 * Lo-Res graphics + 4-line text HUD in the classic $0400-$07FF text/Lo-Res
 * page 1.  No kernel, firmware, wozcube, or Makefile bytes are touched.
 *
 * Memory contract:
 *   - page1 is the 1024-byte $0400-$07FF text/Lo-Res page (on 65C02 pass
 *     (uint8_t *)0x0400; on HOST pass a 1024-byte buffer).
 *   - Every visible character cell is 40 bytes at
 *     page1 + woz_lores_row_off[r] + x, r in 0..23, x in 0..39.
 *   - Lo-Res graphics uses screen rows 0..19, two vertical pixels per
 *     byte: low nibble = even y, high nibble = odd y (40x40 pixels = 800 B).
 *   - HUD text uses screen rows 20..23 (4 lines x 40 chars = 160 B).
 *   - HARD SCREEN-HOLE INVARIANT: no operation in this header ever writes
 *     an Apple //e screen hole: page offsets +$78..+$7F, +$F8..+$FF,
 *     +$178..+$17F, +$1F8..+$1FF, +$278..+$27F, +$2F8..+$2FF,
 *     +$378..+$37F, +$3F8..+$3FF (absolute $0478-$047F ... $07F8-$07FF).
 *
 * Softswitch / display-ownership contract (caller responsibilities):
 *   - ONLY call woz_lores_enter() from a local console: verify stdout
 *     with SYS_FDSTAT (maux_fdstat(1)) is a local Apple IIe console
 *     (CI_FDST_CON0..CON3 = $80..$83).  NEVER enter Lo-Res on a telnet or
 *     serial PTY/remote fd ($85..$8D and above).
 *   - Install SIGINT, SIGTERM and SIGHUP handlers BEFORE entering and have
 *     them call woz_lores_leave(&saved) to restore text/mixed/page/80-col
 *     softswitches; restore terminal state and exit cleanly.
 *   - Pause/inhibit crtblank while this engine owns the display, and do
 *     not print ANSI text while in graphics mode (the 4 text rows are
 *     written directly in page 1).
 *   - The engine is page-1 mixed-mode Lo-Res ($C053 MIXSET, $C050 TXTCLR,
 *     $C054 TXTPAGE1, $C00C 80COLOFF).  Entering from hires is not a
 *     supported console state (on the direct Wozix console HIRES is off);
 *     the original softswitch readings are saved for restoration.
 *
 * Host tests mock the softswitch bus through woz_lores_bus_t and call
 * woz_lores_enter_bus()/woz_lores_leave_bus().  On 65C02 the direct
 * woz_lores_enter()/woz_lores_leave() wrappers read/write $C0xx.
 * Guard guest-only code with lowercase #if defined(__mos__).
 */
#ifndef MAUX_WOZ_LORES_H
#define MAUX_WOZ_LORES_H

#include <stdint.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define WOZ_LORES_UNUSED __attribute__((unused))
#define WOZ_LORES_INLINE static inline __attribute__((unused))
#define WOZ_LORES_NOINLINE static __attribute__((noinline, unused))
#else
#define WOZ_LORES_UNUSED
#define WOZ_LORES_INLINE static inline
#define WOZ_LORES_NOINLINE static
#endif

/* SYS_FDSTAT fd-kind bytes (inc/sc.devfd.equ, CI_FDST_CON0..3). */
#define WOZ_LORES_FDSTAT_CON0 0x80
#define WOZ_LORES_FDSTAT_CON3 0x83
#define WOZ_LORES_FDSTAT_PTY_FIRST 0x85
#define WOZ_LORES_FDSTAT_PTY_LAST  0x8D

/* True only for the four local Apple IIe console devices ($80..$83).
 * Remote/serial PTYs ($85..$8D) must never be switched into Lo-Res. */
WOZ_LORES_INLINE int woz_lores_is_local_console(int fdstat_kind)
{
    return fdstat_kind >= WOZ_LORES_FDSTAT_CON0 &&
           fdstat_kind <= WOZ_LORES_FDSTAT_CON3;
}

WOZ_LORES_INLINE int woz_lores_fdstat_is_local_console(int fdstat_kind)
{
    return woz_lores_is_local_console(fdstat_kind);
}

/* Exact Apple //e text/Lo-Res row base offsets for screen rows 0..23:
 * group 0 rows 0..7 at $000/$080/.../$380, group 1 rows 8..15 at
 * $028/$0A8/.../$3A8, group 2 rows 16..23 at $050/$0D0/.../$3D0.
 * Equivalent to ((r & 7) * 0x80) + ((r >> 3) * 0x28). */
static const uint16_t woz_lores_row_off[24] WOZ_LORES_UNUSED = {
      0x000u, 0x080u, 0x100u, 0x180u, 0x200u, 0x280u, 0x300u, 0x380u,
      0x028u, 0x0A8u, 0x128u, 0x1A8u, 0x228u, 0x2A8u, 0x328u, 0x3A8u,
      0x050u, 0x0D0u, 0x150u, 0x1D0u, 0x250u, 0x2D0u, 0x350u, 0x3D0u
};

/* Saved softswitch state.  text/mixed/page2/hires/col80 hold the raw
 * reads of $C01A/$C01B/$C01C/$C01D/$C01F taken before entering Lo-Res. */
typedef struct {
    uint8_t text;
    uint8_t mixed;
    uint8_t page2;
    uint8_t hires;
    uint8_t col80;
} woz_lores_saved_t;

/* Optional host/emulated $C0xx bus for the softswitch helpers.  write()
 * receives the strobe address and a zero data byte; on a real Apple II
 * the data byte is ignored for these softswitches. */
typedef struct {
    uint8_t (*read)(uint16_t addr, void *ctx);
    void (*write)(uint16_t addr, uint8_t value, void *ctx);
    void *ctx;
} woz_lores_bus_t;

/* Save original state and switch to 40-column mixed-mode Lo-Res page 1.
 * Sequence: save $C01A/$C01B/$C01C/$C01D/$C01F; then write
 * $C00C (80COLOFF), $C054 (TXTPAGE1), $C053 (MIXSET), $C050 (TXTCLR). */
WOZ_LORES_INLINE void woz_lores_enter_bus(woz_lores_saved_t *st,
                                         const woz_lores_bus_t *bus)
{
    if (!st || !bus || !bus->read || !bus->write)
        return;
    st->text  = bus->read(0xC01Au, bus->ctx);
    st->mixed = bus->read(0xC01Bu, bus->ctx);
    st->page2 = bus->read(0xC01Cu, bus->ctx);
    st->hires = bus->read(0xC01Du, bus->ctx);
    st->col80 = bus->read(0xC01Fu, bus->ctx);
    bus->write(0xC00Cu, 0u, bus->ctx);  /* 80COLOFF */
    bus->write(0xC054u, 0u, bus->ctx);  /* TXTPAGE1 */
    bus->write(0xC053u, 0u, bus->ctx);  /* MIXSET */
    bus->write(0xC050u, 0u, bus->ctx);  /* TXTCLR (graphics) */
}

/* Restore text/mixed/page and 80-column state saved by enter:
 * $C051 TXTSET; $C053 MIXSET or $C052 MIXCLR; $C055 TXTPAGE2 or
 * $C054 TXTPAGE1; $C00D 80COLON only when 80COL was set on entry. */
WOZ_LORES_INLINE void woz_lores_leave_bus(const woz_lores_saved_t *st,
                                          const woz_lores_bus_t *bus)
{
    if (!st || !bus || !bus->write)
        return;
    bus->write(0xC051u, 0u, bus->ctx);  /* TXTSET */
    bus->write((st->mixed & 0x80u) ? 0xC053u : 0xC052u, 0u, bus->ctx);
    bus->write((st->page2 & 0x80u) ? 0xC055u : 0xC054u, 0u, bus->ctx);
    if (st->col80 & 0x80u)
        bus->write(0xC00Du, 0u, bus->ctx);  /* 80COLON */
}

#if defined(__mos__)
/* Under Wozix userland (RAMRD=1, RAMWRT=1, 80STORE=0), $0400-$07FF maps to
 * Aux RAM.  Enabling 80STORE ($C001) + TXTPAGE1 ($C054) routes ONLY
 * $0400-$07FF reads & writes to Main display RAM while $0800+ code/stack
 * remain in Aux.  Bracket each 1-byte pixel or 40-byte row with php/sei
 * (~30-250 cycles) and immediately clear 80STORE ($C000) so no ISR or
 * context switch ever observes 80STORE=1. */
WOZ_LORES_INLINE uint8_t woz_lores_main_begin(void)
{
    uint8_t flags;
    __asm__ volatile(
        "php\n\tpla\n\tsei\n\tsta $C001\n\tsta $C054"
        : "=a"(flags) :: "cc", "memory");
    return flags;
}

WOZ_LORES_INLINE void woz_lores_main_end(uint8_t flags)
{
    __asm__ volatile(
        "sta $C000\n\tpha\n\tplp"
        :: "a"(flags) : "cc", "memory");
}

/* Double Lo-Res Aux-bank window: 80STOREON ($C001) + TXTPAGE2 ($C055)
 * routes $0400-$07FF to Aux display RAM; end always restores TXTPAGE1
 * ($C054) and clears 80STORE ($C000) before restoring IRQ flags. */
WOZ_LORES_INLINE uint8_t woz_lores_aux_begin(void)
{
    uint8_t flags;
    __asm__ volatile(
        "php\n\tpla\n\tsei\n\tsta $C001\n\tsta $C055"
        : "=a"(flags) :: "cc", "memory");
    return flags;
}

WOZ_LORES_INLINE void woz_lores_aux_end(uint8_t flags)
{
    __asm__ volatile(
        "sta $C054\n\tsta $C000\n\tpha\n\tplp"
        :: "a"(flags) : "cc", "memory");
}

static void woz_lores_fill_rows(uint8_t *page1, int n_rows, uint8_t fill)
{
    int r, x;
    for (r = 0; r < n_rows; ++r) {
        uint8_t *row = page1 + woz_lores_row_off[r];
        uint8_t fl = woz_lores_main_begin();
        for (x = 0; x < 40; ++x)
            row[x] = fill;
        woz_lores_main_end(fl);
    }
}
#endif

/* Clear the 20 Lo-Res screen rows (40x40 pixels, 800 bytes).  Rows 20..23
 * (the HUD text) and all screen holes are untouched. */
WOZ_LORES_INLINE void woz_lores_clear(uint8_t *page1, uint8_t color)
{
    uint8_t fill;
    if (!page1)
        return;
    fill = (uint8_t)((color & 0x0Fu) | ((color & 0x0Fu) << 4));
#if defined(__mos__)
    woz_lores_fill_rows(page1, 20, fill);
#else
    {
        int r, x;
        for (r = 0; r < 20; ++r) {
            uint8_t *row = page1 + woz_lores_row_off[r];
            for (x = 0; x < 40; ++x)
                row[x] = fill;
        }
    }
#endif
}

/* Plot one of the 40x40 Lo-Res pixels: even y -> low nibble, odd y ->
 * high nibble.  Out-of-range coordinates are clipped (no write). */
WOZ_LORES_INLINE void woz_lores_plot(uint8_t *page1, int x, int y,
                                     uint8_t color)
{
    uint8_t c;
    uint8_t *p;

    if (!page1 || x < 0 || x >= 40 || y < 0 || y >= 40)
        return;
    p = page1 + woz_lores_row_off[y >> 1] + x;
    c = (uint8_t)(color & 0x0Fu);
#if defined(__mos__)
    {
        uint8_t fl = woz_lores_main_begin();
        if (y & 1)
            *p = (uint8_t)((*p & 0x0Fu) | (uint8_t)(c << 4));
        else
            *p = (uint8_t)((*p & 0xF0u) | c);
        woz_lores_main_end(fl);
    }
#else
    if (y & 1)
        *p = (uint8_t)((*p & 0x0Fu) | (uint8_t)(c << 4));
    else
        *p = (uint8_t)((*p & 0xF0u) | c);
#endif
}

/* Cohen-Sutherland outcodes for the 40x40 pixel viewport. */
WOZ_LORES_INLINE int woz_lores_outcode(int32_t x, int32_t y)
{
    int c = 0;

    if (x < 0) c |= 1;
    else if (x > 39) c |= 2;
    if (y < 0) c |= 4;
    else if (y > 39) c |= 8;
    return c;
}

/* Clip a line segment to [0,39] x [0,39].  Returns 1 if any part remains,
 * 0 if the segment is completely outside.  The slow clipping path is only
 * entered for segments with an out-of-range endpoint; visible lines stay
 * on the 16-bit Bresenham fast path. */
WOZ_LORES_INLINE int woz_lores_clip(int *x0p, int *y0p, int *x1p, int *y1p)
{
    int32_t x0 = *x0p, y0 = *y0p, x1 = *x1p, y1 = *y1p;
    int c0 = woz_lores_outcode(x0, y0);
    int c1 = woz_lores_outcode(x1, y1);

    while (c0 | c1) {
        int c;
        int32_t x, y;

        if (c0 & c1)
            return 0;
        c = c0 ? c0 : c1;
        if (c & 1) {
            x = 0;
            y = y0 + (y1 - y0) * (0 - x0) / (x1 - x0);
        } else if (c & 2) {
            x = 39;
            y = y0 + (y1 - y0) * (39 - x0) / (x1 - x0);
        } else if (c & 4) {
            y = 0;
            x = x0 + (x1 - x0) * (0 - y0) / (y1 - y0);
        } else {
            y = 39;
            x = x0 + (x1 - x0) * (39 - y0) / (y1 - y0);
        }
        if (c == c0) {
            x0 = x; y0 = y;
            c0 = woz_lores_outcode(x0, y0);
        } else {
            x1 = x; y1 = y;
            c1 = woz_lores_outcode(x1, y1);
        }
    }
    *x0p = (int)x0; *y0p = (int)y0;
    *x1p = (int)x1; *y1p = (int)y1;
    return 1;
}

/* Fast 16-bit integer Bresenham line across all 8 octants with clipping.
 * The per-pixel loop is entirely int-sized (16-bit on 65C02) and writes
 * only through woz_lores_plot(), so screen rows are always 0..19 and
 * every byte touched is base + row_off[r] + x for x in 0..39. */
WOZ_LORES_INLINE void woz_lores_line(uint8_t *page1, int x0, int y0,
                                     int x1, int y1, uint8_t color)
{
    int dx, dy, sx, sy, err;

    if (!page1)
        return;
    if (x0 < 0 || x0 >= 40 || y0 < 0 || y0 >= 40 ||
        x1 < 0 || x1 >= 40 || y1 < 0 || y1 >= 40) {
        if (!woz_lores_clip(&x0, &y0, &x1, &y1))
            return;
    }
    dx = x1 - x0;
    dy = y1 - y0;
    sx = dx < 0 ? -1 : 1;
    sy = dy < 0 ? -1 : 1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    err = dx - dy;
    for (;;) {
        int e2;
        woz_lores_plot(page1, x0, y0, color);
        if (x0 == x1 && y0 == y1)
            break;
        e2 = err * 2;
        if (e2 > -dy) {
            err -= dy;
            x0 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y0 += sy;
        }
    }
}

/* Write one 40-column HUD line to screen rows 20..23 (hud_row 0..3).
 * Normal Apple II text has bit 7 set; shorter text is padded to 40 cols
 * with 0xA0 spaces.  Invalid hud_row is ignored. */
WOZ_LORES_INLINE void woz_lores_hud_row(uint8_t *page1, int hud_row,
                                        const char *text)
{
    uint8_t *row;
    const char *p = text;
    int x;

    if (!page1 || hud_row < 0 || hud_row > 3)
        return;
    row = page1 + woz_lores_row_off[20 + hud_row];
#if defined(__mos__)
    {
        uint8_t fl = woz_lores_main_begin();
        for (x = 0; x < 40; ++x) {
            if (p && *p) {
                row[x] = (uint8_t)((uint8_t)*p | 0x80u);
                ++p;
            } else {
                row[x] = 0xA0u;
            }
        }
        woz_lores_main_end(fl);
    }
#else
    for (x = 0; x < 40; ++x) {
        if (p && *p) {
            row[x] = (uint8_t)((uint8_t)*p | 0x80u);
            ++p;
        } else {
            row[x] = 0xA0u;
        }
    }
#endif
}

/* Save/restore the 4 HUD text rows (160 visible bytes, rows 20..23). */
WOZ_LORES_INLINE void woz_lores_hud_save(const uint8_t *page1,
                                         uint8_t saved[160])
{
    int r, x, n = 0;

    if (!page1 || !saved)
        return;
    for (r = 20; r < 24; ++r)
        for (x = 0; x < 40; ++x)
            saved[n++] = page1[woz_lores_row_off[r] + x];
}

WOZ_LORES_INLINE void woz_lores_hud_restore(uint8_t *page1,
                                            const uint8_t saved[160])
{
    int r, x, n = 0;

    if (!page1 || !saved)
        return;
    for (r = 20; r < 24; ++r)
        for (x = 0; x < 40; ++x)
            page1[woz_lores_row_off[r] + x] = saved[n++];
}

/* Blit a shadow framebuffer (20 rows x 40 bytes = 800 B, row-major) into
 * page-1 graphics rows 0..19.  Only the 40 visible bytes of each row are
 * written at page1 + woz_lores_row_off[r]; rows 20..23 and all 64 screen
 * holes are untouched.  On 65C02 each row copy is bracketed by one
 * 80STORE/TXTPAGE1 window (20 brackets total instead of per-pixel), so
 * only Main $0400-$07FF is written; on HOST the copy is direct. */
WOZ_LORES_NOINLINE void woz_lores_blit(uint8_t *page1, const uint8_t fb[800])
{
    const uint8_t *src = fb;
    uint8_t r;

    if (!page1 || !fb)
        return;
    for (r = 0; r < 20u; ++r) {
        uint8_t *dst = page1 + woz_lores_row_off[r];
#if defined(__mos__)
        uint8_t fl = woz_lores_main_begin();
        uint8_t x;
        for (x = 0; x < 40u; ++x)
            dst[x] = src[x];
        woz_lores_main_end(fl);
#else
        memcpy(dst, src, 40u);
#endif
        src += 40;
    }
}

#if defined(__mos__)
/* 65C02 direct wrappers: $C0xx softswitches at fixed addresses. */
#include <maux.h>

WOZ_LORES_INLINE int woz_lores_stdout_is_local_console(void)
{
    return woz_lores_is_local_console(maux_fdstat(1));
}

WOZ_LORES_INLINE void woz_lores_enter(woz_lores_saved_t *st)
{
    volatile uint8_t *p;

    if (!st)
        return;
    st->text  = *(volatile uint8_t *)0xC01Au;
    st->mixed = *(volatile uint8_t *)0xC01Bu;
    st->page2 = *(volatile uint8_t *)0xC01Cu;
    st->hires = *(volatile uint8_t *)0xC01Du;
    st->col80 = *(volatile uint8_t *)0xC01Fu;
    p = (volatile uint8_t *)0xC00Cu; *p = 0u;  /* 80COLOFF */
    p = (volatile uint8_t *)0xC054u; *p = 0u;  /* TXTPAGE1 */
    p = (volatile uint8_t *)0xC053u; *p = 0u;  /* MIXSET */
    p = (volatile uint8_t *)0xC050u; *p = 0u;  /* TXTCLR */
}

WOZ_LORES_INLINE void woz_lores_leave(const woz_lores_saved_t *st)
{
    volatile uint8_t *p;

    if (!st)
        return;
    p = (volatile uint8_t *)0xC051u; *p = 0u;  /* TXTSET */
    p = (volatile uint8_t *)((st->mixed & 0x80u) ? 0xC053u : 0xC052u); *p = 0u;
    p = (volatile uint8_t *)((st->page2 & 0x80u) ? 0xC055u : 0xC054u); *p = 0u;
    if (st->col80 & 0x80u) {
        p = (volatile uint8_t *)0xC00Du; *p = 0u;  /* 80COLON */
    }
}
#endif

#endif /* MAUX_WOZ_LORES_H */
