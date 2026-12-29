/* wozcube_fpga.h -- WozGL Slot-4 A2FPGA raster backend (A2-4224, gh#69/#70).
 *
 * Bridges woz_fpga.h Discovery v2 commands to the woz_backend_t vtable.
 * Geometry receives coordinates in the active WozGL viewport; they are
 * scaled to the runtime-discovered FB_W x FB_H and 16-bit clamp-clipped
 * to that framebuffer before X0/Y0/X1/Y1 + CTRL (9-bit X in CTRL[5:4]) are
 * written. CLEAR starts each frame, DRAW_LINE is used for edges and
 * single-pixel vertices, and SWAP_ON_VBLANK ends the frame. Bank 2 is held
 * only during a frame; end_frame/shutdown/probe always restore Bank 0
 * ($C0CF <- 0x00). No literal 128/280 geometry exists in this file.
 *
 * Guest builds use volatile Slot-4 MMIO at $C0C0-$C0CF. Host builds call
 * wozcube_fpga_mmio_read/write weak stubs, overridden by the host mock
 * device in wozcube_fpga_host_test.c or the standalone CLI test link.
 */
#ifndef MAUX_WOZCUBE_FPGA_H
#define MAUX_WOZCUBE_FPGA_H

#include <stdint.h>
#include "wozgl.h"
#include "wozcube_lores.h"
#include "woz_fpga.h"

#if defined(__mos__) || defined(__MOS__) || defined(__llvm_mos__)
static WOZ_FPGA_UNUSED uint8_t wc_fpga_mmio_read_host(uint16_t addr, void *ctx)
{
    (void)ctx;
    return *(volatile uint8_t *)addr;
}
static WOZ_FPGA_UNUSED void wc_fpga_mmio_write_host(uint16_t addr, uint8_t v,
                                                     void *ctx)
{
    (void)ctx;
    *(volatile uint8_t *)addr = v;
}
#else
extern uint8_t wozcube_fpga_mmio_read(uint16_t addr);
extern void wozcube_fpga_mmio_write(uint16_t addr, uint8_t val);
#ifndef WOZCUBE_FPGA_NO_WEAK_MMIO
__attribute__((weak)) uint8_t wozcube_fpga_mmio_read(uint16_t addr)
{
    (void)addr;
    return 0;
}
__attribute__((weak)) void wozcube_fpga_mmio_write(uint16_t addr, uint8_t val)
{
    (void)addr;
    (void)val;
}
#endif
static WOZ_FPGA_UNUSED uint8_t wc_fpga_mmio_read_host(uint16_t addr, void *ctx)
{
    (void)ctx;
    return wozcube_fpga_mmio_read(addr);
}
static WOZ_FPGA_UNUSED void wc_fpga_mmio_write_host(uint16_t addr, uint8_t v,
                                                     void *ctx)
{
    (void)ctx;
    wozcube_fpga_mmio_write(addr, v);
}
#endif

static woz_fpga_bus_t wc_fpga_bus = {
    wc_fpga_mmio_read_host, wc_fpga_mmio_write_host, NULL
};
static woz_fpga_t wc_fpga_dev;
static uint8_t wc_fpga_prepared;
static int wc_fpga_reason_code = WZFPGA_ERR_STATE;

static WOZ_FPGA_UNUSED int wc_fpga_scale_axis(int v, int src, int dst)
{
    if (src <= 0 || src == dst) return v;
    if (src == 1) return 0;
    return (int)(((int32_t)v * (dst - 1)) / (src - 1));
}

/* 16-bit clamp clip (A2-4229 compact): endpoint clamp only, no 32-bit
 * mul/div in the submit path. Geometry points arrive viewport-clamped,
 * so clamped endpoints differ from true intersections only for edges
 * crossing the framebuffer boundary (wireframe demo semantics). */
static WOZ_FPGA_UNUSED int wc_fpga_clamp16(int v, int mx)
{
    return v < 0 ? 0 : (v > mx ? mx : v);
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC void wc_fpga_draw(int16_t x0, int16_t y0, int16_t x1,
                                          int16_t y1)
{
    int vw = wz.inited ? (int)wz.vpw : (int)wc_fpga_dev.caps.fb_w;
    int vh = wz.inited ? (int)wz.vph : (int)wc_fpga_dev.caps.fb_h;
    int ix0 = x0, iy0 = y0, ix1 = x1, iy1 = y1;

    if (vw != (int)wc_fpga_dev.caps.fb_w) {
        ix0 = wc_fpga_scale_axis(ix0, vw, (int)wc_fpga_dev.caps.fb_w);
        ix1 = wc_fpga_scale_axis(ix1, vw, (int)wc_fpga_dev.caps.fb_w);
    }
    if (vh != (int)wc_fpga_dev.caps.fb_h) {
        iy0 = wc_fpga_scale_axis(iy0, vh, (int)wc_fpga_dev.caps.fb_h);
        iy1 = wc_fpga_scale_axis(iy1, vh, (int)wc_fpga_dev.caps.fb_h);
    }
    {
        int mx = (int)wc_fpga_dev.caps.fb_w - 1;
        int my = (int)wc_fpga_dev.caps.fb_h - 1;
        /* FPGA-03: trivial off-screen reject before clamping. */
        if ((ix0 < 0 && ix1 < 0) || (ix0 > mx && ix1 > mx) ||
            (iy0 < 0 && iy1 < 0) || (iy0 > my && iy1 > my))
            return;
        ix0 = wc_fpga_clamp16(ix0, mx); ix1 = wc_fpga_clamp16(ix1, mx);
        iy0 = wc_fpga_clamp16(iy0, my); iy1 = wc_fpga_clamp16(iy1, my);
    }
    (void)woz_fpga_draw_line(&wc_fpga_dev, ix0, iy0, ix1, iy1, 0x0Fu);
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC int wozcube_fpga_init(void)
{
    if (!wc_fpga_prepared) return -1;
    woz_lores_stop_flag = 0;
    if (wozcube_lores_install_signals() != 0)
        return -1;
    wzSetDisplayCaps(wc_fpga_dev.caps.fb_w, wc_fpga_dev.caps.fb_h,
                     wc_fpga_dev.caps.fb_bpp, wc_fpga_dev.caps.fb_flags,
                     wc_fpga_dev.caps.fpga_abi,
                     wc_fpga_dev.caps.fpga_target_class);
    return 0;
}
static WOZ_FPGA_UNUSED WOZ_FPGA_LC void wozcube_fpga_begin(void)
{
    (void)woz_fpga_begin_frame(&wc_fpga_dev);
}
static WOZ_FPGA_UNUSED WOZ_FPGA_LC void wozcube_fpga_draw_edge(int16_t x0, int16_t y0,
                                                   int16_t x1, int16_t y1,
                                                   uint8_t depth)
{
    (void)depth;
    wc_fpga_draw(x0, y0, x1, y1);
}
static WOZ_FPGA_UNUSED WOZ_FPGA_LC void wozcube_fpga_draw_vertex(int16_t x, int16_t y,
                                                     uint8_t depth)
{
    (void)depth;
    wc_fpga_draw(x, y, x, y);
}
static WOZ_FPGA_UNUSED void wozcube_fpga_set_hud(const char *line)
{
    (void)line; /* FPGA overlay has no text framebuffer */
}
static WOZ_FPGA_UNUSED WOZ_FPGA_LC int wozcube_fpga_end(void)
{
    return woz_fpga_end_frame(&wc_fpga_dev);
}
static WOZ_FPGA_UNUSED WOZ_FPGA_LC void wozcube_fpga_shutdown(void)
{
    woz_fpga_shutdown(&wc_fpga_dev);
    wc_fpga_dev.attached = 0;
    wc_fpga_dev.bank = 0;
    wc_fpga_dev.error = 0;
    wc_fpga_dev.color = 0xFFu;
    wc_fpga_prepared = 0;
    wozcube_lores_restore_signals();
}

static woz_backend_t wozcube_fpga_backend = {
    "fpga", 0, 0, 1, 1,
    wozcube_fpga_init, wozcube_fpga_begin, wozcube_fpga_draw_edge,
    wozcube_fpga_draw_vertex, wozcube_fpga_set_hud, wozcube_fpga_end,
    wozcube_fpga_shutdown
};

static WOZ_FPGA_UNUSED WOZ_FPGA_LC int wozcube_fpga_prepare(void)
{
    int r;
    memset(&wc_fpga_dev, 0, sizeof wc_fpga_dev);
    wc_fpga_dev.bus = &wc_fpga_bus;
    wc_fpga_dev.color = 0xFFu;
    r = woz_fpga_probe(&wc_fpga_bus, &wc_fpga_dev.caps);
    if (r == WZFPGA_OK) wc_fpga_dev.attached = 1;
    wc_fpga_reason_code = r;
    if (r != WZFPGA_OK) {
        wc_fpga_prepared = 0;
        return r;
    }
    wc_fpga_prepared = 1;
    wozcube_fpga_backend.width = wc_fpga_dev.caps.fb_w;
    wozcube_fpga_backend.height = wc_fpga_dev.caps.fb_h;
    return WZFPGA_OK;
}
static WOZ_FPGA_UNUSED WOZ_FPGA_LC int wozcube_fpga_attach(void)
{
    return wozcube_fpga_prepare();
}
static WOZ_FPGA_UNUSED void wozcube_fpga_detach(void)
{
    wozcube_fpga_shutdown();
}
static WOZ_FPGA_UNUSED const char *wozcube_fpga_reason(void)
{
    return wzfpga_reason_name(wc_fpga_reason_code);
}
static WOZ_FPGA_UNUSED const woz_fpga_caps_t *wozcube_fpga_caps(void)
{
    return &wc_fpga_dev.caps;
}

#endif /* MAUX_WOZCUBE_FPGA_H */
