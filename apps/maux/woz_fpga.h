/* woz_fpga.h -- Slot-4 Bank-2 A2FPGA Discovery v2 raster client (A2-4224).
 *
 * Hardware contract: firmware/wpu-fpga/rtl/a2fpga_raster.v + a2fpga_coproc_top.v
 * at Config 2 / Discovery v2 (CAP_ABI=0x02, TARGET_CLASS=0x01):
 *   window: $C0C0-$C0CF (single slot, off[3:0] only; never $C400-$C4FF MB4
 *           IOSEL and never Slot-5 $C0D0-$C0DF)
 *   $C0CF  shared bank select: 0x00 Bank 0 passive tap (reset default),
 *          0x02 Bank 2 raster (only when ENABLE_RASTER=1), others ignored.
 *   Bank 2 $C0C0 CTRL  W: b0 CLEAR, b1 DRAW_LINE, b2 SWAP_ON_VBLANK,
 *                         b3 OVERLAY_ENABLE, b7 soft RESET;
 *                         DRAW_LINE uses b4=X0[8], b5=X1[8] (9-bit X).
 *                     R: b3 overlay enable.
 *          $C0C1 STATUS R: b0 BUSY, b1 VBLANK, b2 FRONT_BUF,
 *                         b3 SWAP_PENDING, b4 OVERLAY_ON, b5 ERR.
 *          $C0C2 ID=0x52; $C0C3 CAPS=0x07 legacy word.
 *          $C0C4-$C0C7 X0/Y0/X1/Y1 low bytes; $C0C8 COLOR b0 on, b7..4 palette.
 *          $C0C9 CAP_SEL RW (0x00..0x11); $C0CA CAP_DATA RO.
 *          $C0CB CAP_ABI=0x02; $C0CC TARGET_CLASS; $C0CD RING_AW;
 *          $C0CE FB_FORMAT=0x01; $C0CF shared bank register (unmapped here).
 * Indexed CAP_SEL/CAP_DATA (Discovery v2):
 *   00 ABI, 01 TARGET_CLASS, 02/03 FB_W LE16, 04/05 FB_H LE16,
 *   06 FB_BPP, 07 DOUBLE_BUF, 08 RING_AW, 09 FEATURE_LO, 0A FEATURE_HI,
 *   0B 'W', 0C 'P', 0D FB_FLAGS, 0E/0F FB_STRIDE LE16,
 *   10/11 MODE_CAPS LE16.
 *
 * Fail-closed probe: WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 never touch the
 * bus; otherwise select Bank 2, verify ID/CAP_ABI and the immutable indexed
 * capability table, then ALWAYS write $C0CF <- 0x00 (Bank 0 restore) on
 * every exit/error path so passive prediction and MB4 coexistence persist.
 * No dimensions are hardcoded here: every backend limit comes from the
 * discovered FB_W/FB_H/FB_FLAGS/FB_STRIDE fields.
 */
#ifndef MAUX_WOZ_FPGA_H
#define MAUX_WOZ_FPGA_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__GNUC__) || defined(__clang__)
#define WOZ_FPGA_UNUSED __attribute__((unused))
#else
#define WOZ_FPGA_UNUSED
#endif

/* A2-4229: cold probe/backend in .lc.text ($D000 overlay) on guest LC builds. */
#if defined(WOZCUBE_USE_LC) && (defined(__mos__) || defined(__CC65__))
#define WOZ_FPGA_LC __attribute__((noinline, section(".lc.text")))
#else
#define WOZ_FPGA_LC
#endif
#ifndef WOZCUBE_LC
#define WOZCUBE_LC WOZ_FPGA_LC
#endif

#define WZFPGA_BASE        0xC0C0u
#define WZFPGA_BANK_REG    0xC0CFu
#define WZFPGA_BANK_PASSIVE 0x00u
#define WZFPGA_BANK_RASTER  0x02u

/* Bank-2 register offsets. */
#define WZFPGA_REG_CTRL      0x00u
#define WZFPGA_REG_STATUS    0x01u
#define WZFPGA_REG_ID        0x02u
#define WZFPGA_REG_CAPS      0x03u
#define WZFPGA_REG_X0        0x04u
#define WZFPGA_REG_Y0        0x05u
#define WZFPGA_REG_X1        0x06u
#define WZFPGA_REG_Y1        0x07u
#define WZFPGA_REG_COLOR     0x08u
#define WZFPGA_REG_CAP_SEL   0x09u
#define WZFPGA_REG_CAP_DATA  0x0Au
#define WZFPGA_REG_CAP_ABI   0x0Bu
#define WZFPGA_REG_TARGET    0x0Cu
#define WZFPGA_REG_RING_AW   0x0Du
#define WZFPGA_REG_FB_FORMAT 0x0Eu

#define WZFPGA_ID            0x52u
#define WZFPGA_CAP_ABI_V2    0x02u
#define WZFPGA_FB_FORMAT_1  0x01u

/* CTRL bits. */
#define WZFPGA_CTRL_CLEAR   0x01u
#define WZFPGA_CTRL_DRAW    0x02u
#define WZFPGA_CTRL_SWAP    0x04u
#define WZFPGA_CTRL_OVERLAY 0x08u
#define WZFPGA_CTRL_X0_HI   0x10u
#define WZFPGA_CTRL_X1_HI   0x20u
#define WZFPGA_CTRL_RESET   0x80u

/* STATUS bits. */
#define WZFPGA_ST_BUSY         0x01u
#define WZFPGA_ST_VBLANK       0x02u
#define WZFPGA_ST_FRONT_BUF    0x04u
#define WZFPGA_ST_SWAP_PENDING 0x08u
#define WZFPGA_ST_OVERLAY      0x10u
#define WZFPGA_ST_ERR          0x20u

/* Discovery v2 indexed selectors. */
#define WZFPGA_CAP_ABI_IDX        0x00u
#define WZFPGA_CAP_TARGET_IDX     0x01u
#define WZFPGA_CAP_FB_W_LO_IDX    0x02u
#define WZFPGA_CAP_FB_W_HI_IDX    0x03u
#define WZFPGA_CAP_FB_H_LO_IDX    0x04u
#define WZFPGA_CAP_FB_H_HI_IDX    0x05u
#define WZFPGA_CAP_FB_BPP_IDX     0x06u
#define WZFPGA_CAP_DOUBLE_BUF_IDX 0x07u
#define WZFPGA_CAP_RING_AW_IDX    0x08u
#define WZFPGA_CAP_FEATURE_LO_IDX 0x09u
#define WZFPGA_CAP_FEATURE_HI_IDX 0x0Au
#define WZFPGA_CAP_SIG_W_IDX      0x0Bu
#define WZFPGA_CAP_SIG_P_IDX      0x0Cu
#define WZFPGA_CAP_FB_FLAGS_IDX   0x0Du
#define WZFPGA_CAP_FB_STRIDE_LO_IDX 0x0Eu
#define WZFPGA_CAP_FB_STRIDE_HI_IDX 0x0Fu
#define WZFPGA_CAP_MODE_LO_IDX    0x10u
#define WZFPGA_CAP_MODE_HI_IDX    0x11u

/* FB_FLAGS bits (Config 2 = 0x0F). */
#define WZFPGA_FB_FLAG_DOUBLE_BUF 0x01u
#define WZFPGA_FB_FLAG_X9_CTRL    0x02u
#define WZFPGA_FB_FLAG_STRIDE_OK  0x04u
#define WZFPGA_FB_FLAG_PACKED     0x08u
#define WZFPGA_FEATURE_LINE_RASTER 0x01u

/* Probe / device result codes. */
enum {
    WZFPGA_OK = 0,
    WZFPGA_ERR_NO_OFFLOAD,
    WZFPGA_ERR_ABSENT,
    WZFPGA_ERR_ABI,
    WZFPGA_ERR_CAPS,
    WZFPGA_ERR_ARG,
    WZFPGA_ERR_BOUNDS,
    WZFPGA_ERR_TIMEOUT,
    WZFPGA_ERR_STATE
};

static const char *const wzfpga_reason_names[] = {
    "FPGA_OK", "FPGA_NO_OFFLOAD", "FPGA_ABSENT", "FPGA_ABI", "FPGA_CAPS",
    "FPGA_ARG", "FPGA_BOUNDS", "FPGA_TIMEOUT", "FPGA_STATE"
};

typedef struct {
    uint8_t (*read)(uint16_t addr, void *ctx);
    void (*write)(uint16_t addr, uint8_t val, void *ctx);
    void *ctx;
} woz_fpga_bus_t;

typedef struct {
    uint16_t fb_w, fb_h, fb_stride;
    uint8_t fb_bpp, fb_flags, fpga_abi, fpga_target_class, ring_aw;
    uint8_t double_buf, feature_lo, feature_hi, mode_caps_lo, mode_caps_hi;
} woz_fpga_caps_t;

typedef struct {
    const woz_fpga_bus_t *bus;
    woz_fpga_caps_t caps;
    uint8_t attached, bank, error, color;
} woz_fpga_t;

#define WZFPGA_POLL_LIMIT 60000u

static WOZ_FPGA_UNUSED int woz_fpga_offload_enabled(void)
{
    const char *v = getenv("WOZIX_NO_OFFLOAD");
    if (v && v[0] == '1' && v[1] == '\0') return 0;
    v = getenv("WOZIX_OFFLOAD");
    if (v && v[0] == '0' && v[1] == '\0') return 0;
    return 1;
}

static WOZ_FPGA_UNUSED int woz_fpga_trace_enabled(void)
{
    const char *v = getenv("WOZIX_OFFLOAD_TRACE");
    return v && v[0] == '1' && v[1] == '\0';
}

static WOZ_FPGA_UNUSED const char *wzfpga_reason_name(int code)
{
    if (code < 0 || code > (int)WZFPGA_ERR_STATE)
        return "FPGA_STATE";
    return wzfpga_reason_names[code];
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC void woz_fpga_trace_report(int code)
{
    const char *r;
    if (!woz_fpga_trace_enabled()) return;
    r = wzfpga_reason_name(code);
    if (code == WZFPGA_OK) {
        (void)!write(2, "woz_fpga: backend=slot4-2 reason=", 33);
    } else {
        (void)!write(2, "woz_fpga: backend=sw reason=", 28);
    }
    (void)!write(2, r, strlen(r));
    (void)!write(2, "\n", 1);
}

static WOZ_FPGA_UNUSED uint8_t wzfpga_rd(const woz_fpga_bus_t *b, uint8_t off)
{
    return b->read((uint16_t)(WZFPGA_BASE + off), b->ctx);
}

static WOZ_FPGA_UNUSED void wzfpga_wr(const woz_fpga_bus_t *b, uint8_t off,
                                      uint8_t val)
{
    b->write((uint16_t)(WZFPGA_BASE + off), val, b->ctx);
}

/* Out-of-line writer for cold probe/teardown paths: avoids duplicating the
 * indirect-call setup in .lc.text while keeping the hot draw path inline. */
static WOZ_FPGA_UNUSED WOZ_FPGA_LC void wzfpga_wr_cold(const woz_fpga_bus_t *b,
                                                      uint8_t off, uint8_t val)
{
    b->write((uint16_t)(WZFPGA_BASE + off), val, b->ctx);
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC uint8_t wzfpga_cap_read(const woz_fpga_bus_t *b,
                                               uint8_t idx)
{
    wzfpga_wr_cold(b, WZFPGA_REG_CAP_SEL, idx);
    return wzfpga_rd(b, WZFPGA_REG_CAP_DATA);
}

/* Fail-closed Bank-2 Discovery v2 probe. Always restores Bank 0 when the
 * bus was touched; WOZIX_NO_OFFLOAD=1 performs zero bus accesses. */
static WOZ_FPGA_UNUSED WOZ_FPGA_LC int woz_fpga_probe(const woz_fpga_bus_t *bus,
                                          woz_fpga_caps_t *caps)
{
    woz_fpga_caps_t c;
    uint8_t raw[18];
    uint8_t i, touched = 0;
    int reason = WZFPGA_OK;

    memset(&c, 0, sizeof c);
    if (caps != NULL) memset(caps, 0, sizeof *caps);

    if (bus == NULL || bus->read == NULL || bus->write == NULL) {
        reason = WZFPGA_ERR_ARG;
        goto out;
    }
    if (!woz_fpga_offload_enabled()) {
        reason = WZFPGA_ERR_NO_OFFLOAD;
        goto out;
    }
    wzfpga_wr_cold(bus, 0x0Fu, WZFPGA_BANK_RASTER);
    touched = 1;
    if (wzfpga_rd(bus, WZFPGA_REG_ID) != WZFPGA_ID) {
        reason = WZFPGA_ERR_ABSENT;
        goto out;
    }
    if (wzfpga_rd(bus, WZFPGA_REG_CAP_ABI) != WZFPGA_CAP_ABI_V2) {
        reason = WZFPGA_ERR_ABI;
        goto out;
    }
    for (i = 0; i < 18; ++i)
        raw[i] = wzfpga_cap_read(bus, i);
    c.fpga_abi = raw[WZFPGA_CAP_ABI_IDX];
    c.fpga_target_class = raw[WZFPGA_CAP_TARGET_IDX];
    c.fb_w = (uint16_t)raw[WZFPGA_CAP_FB_W_LO_IDX] |
             (uint16_t)((uint16_t)raw[WZFPGA_CAP_FB_W_HI_IDX] << 8);
    c.fb_h = (uint16_t)raw[WZFPGA_CAP_FB_H_LO_IDX] |
             (uint16_t)((uint16_t)raw[WZFPGA_CAP_FB_H_HI_IDX] << 8);
    c.fb_bpp = raw[WZFPGA_CAP_FB_BPP_IDX];
    c.double_buf = raw[WZFPGA_CAP_DOUBLE_BUF_IDX];
    c.ring_aw = raw[WZFPGA_CAP_RING_AW_IDX];
    c.feature_lo = raw[WZFPGA_CAP_FEATURE_LO_IDX];
    c.feature_hi = raw[WZFPGA_CAP_FEATURE_HI_IDX];
    c.fb_flags = raw[WZFPGA_CAP_FB_FLAGS_IDX];
    c.fb_stride = (uint16_t)raw[WZFPGA_CAP_FB_STRIDE_LO_IDX] |
                  (uint16_t)((uint16_t)raw[WZFPGA_CAP_FB_STRIDE_HI_IDX] << 8);
    c.mode_caps_lo = raw[WZFPGA_CAP_MODE_LO_IDX];
    c.mode_caps_hi = raw[WZFPGA_CAP_MODE_HI_IDX];
    if (c.fpga_abi != WZFPGA_CAP_ABI_V2 ||
        raw[WZFPGA_CAP_SIG_W_IDX] != (uint8_t)'W' ||
        raw[WZFPGA_CAP_SIG_P_IDX] != (uint8_t)'P') {
        reason = WZFPGA_ERR_ABI;
        goto out;
    }
    /* Compact validation (A2-4229): indexed table is authoritative;
     * direct TARGET/RING/FB_FORMAT mirrors are covered by ID + direct
     * CAP_ABI checks above and the indexed fields below. */
    if (c.fb_w == 0 || c.fb_w > 512 || c.fb_h == 0 || c.fb_h > 255 ||
        c.fb_bpp != 1 || c.fb_stride == 0 ||
        c.fb_stride < (uint16_t)((c.fb_w + 7u) >> 3) ||
        c.double_buf != 1 ||
        (c.fb_flags & 0x07u) != 0x07u ||
        (c.feature_lo & WZFPGA_FEATURE_LINE_RASTER) == 0 ||
        (c.ring_aw != 9 && c.ring_aw != 10)) {
        reason = WZFPGA_ERR_CAPS;
        goto out;
    }
    if (caps != NULL) *caps = c;

out:
    if (touched) wzfpga_wr_cold(bus, 0x0Fu, WZFPGA_BANK_PASSIVE);
    if (reason != WZFPGA_OK && caps != NULL) memset(caps, 0, sizeof *caps);
    woz_fpga_trace_report(reason);
    return reason;
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC void woz_fpga_restore_bank0(woz_fpga_t *d)
{
    /* Callers pass an attached device with a valid bus. */
    wzfpga_wr_cold(d->bus, 0x0Fu, WZFPGA_BANK_PASSIVE);
    d->bank = 0;
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC int wzfpga_wait_idle(woz_fpga_t *d,
                                            uint8_t require_no_swap)
{
    uint16_t n;
    for (n = 0; n < WZFPGA_POLL_LIMIT; ++n) {
        uint8_t st = wzfpga_rd(d->bus, WZFPGA_REG_STATUS);
        if (st & WZFPGA_ST_ERR) {
            d->error = 1;
            return WZFPGA_ERR_STATE;
        }
        if (!(st & WZFPGA_ST_BUSY) &&
            (!require_no_swap || !(st & WZFPGA_ST_SWAP_PENDING)))
            return WZFPGA_OK;
    }
    d->error = 1;
    return WZFPGA_ERR_TIMEOUT;
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC int wzfpga_enter(woz_fpga_t *d,
                                                  uint8_t no_swap)
{
    if (d->bank != WZFPGA_BANK_RASTER) {
        wzfpga_wr_cold(d->bus, 0x0Fu, WZFPGA_BANK_RASTER);
        d->bank = WZFPGA_BANK_RASTER;
    }
    if (d->error) return WZFPGA_ERR_STATE;
    return wzfpga_wait_idle(d, no_swap);
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC int woz_fpga_begin_frame(woz_fpga_t *d)
{
    int r;
    if (d == NULL || !d->attached || d->error) return WZFPGA_ERR_STATE;
    r = wzfpga_enter(d, 1);
    if (r != WZFPGA_OK) {
        woz_fpga_restore_bank0(d);
        return r;
    }
    wzfpga_wr(d->bus, WZFPGA_REG_COLOR, 0x0Fu);
    d->color = 0x0Fu;
    wzfpga_wr(d->bus, WZFPGA_REG_CTRL,
              (uint8_t)(WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_CLEAR));
    return WZFPGA_OK;
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC int woz_fpga_draw_line(woz_fpga_t *d, int x0, int y0,
                                              int x1, int y1, uint8_t color)
{
    int r;
    uint8_t ctrl;
    if (d == NULL || !d->attached || d->error) return WZFPGA_ERR_STATE;
    if ((unsigned)x0 >= (unsigned)d->caps.fb_w ||
        (unsigned)x1 >= (unsigned)d->caps.fb_w ||
        (unsigned)y0 >= (unsigned)d->caps.fb_h ||
        (unsigned)y1 >= (unsigned)d->caps.fb_h)
        return WZFPGA_ERR_BOUNDS;
    r = wzfpga_enter(d, 0);
    if (r != WZFPGA_OK) {
        woz_fpga_restore_bank0(d);
        return r;
    }
    wzfpga_wr(d->bus, WZFPGA_REG_X0, (uint8_t)x0);
    wzfpga_wr(d->bus, WZFPGA_REG_Y0, (uint8_t)y0);
    wzfpga_wr(d->bus, WZFPGA_REG_X1, (uint8_t)x1);
    wzfpga_wr(d->bus, WZFPGA_REG_Y1, (uint8_t)y1);
    if (color != d->color) {
        wzfpga_wr(d->bus, WZFPGA_REG_COLOR, color);
        d->color = color;
    }
    ctrl = (uint8_t)(WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_DRAW);
    if (x0 & 0x100) ctrl |= WZFPGA_CTRL_X0_HI;
    if (x1 & 0x100) ctrl |= WZFPGA_CTRL_X1_HI;
    wzfpga_wr(d->bus, WZFPGA_REG_CTRL, ctrl);
    return WZFPGA_OK;
}

static WOZ_FPGA_UNUSED WOZ_FPGA_LC int woz_fpga_end_frame(woz_fpga_t *d)
{
    int r;
    if (d == NULL || !d->attached) return WZFPGA_ERR_STATE;
    if (d->error) {
        woz_fpga_restore_bank0(d);
        return WZFPGA_ERR_STATE;
    }
    r = wzfpga_enter(d, 1);
    if (r != WZFPGA_OK) {
        woz_fpga_restore_bank0(d);
        return r;
    }
    wzfpga_wr(d->bus, WZFPGA_REG_CTRL,
              (uint8_t)(WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_SWAP));
    woz_fpga_restore_bank0(d);
    return WZFPGA_OK;
}

/* Best-effort teardown: select Bank 2, wait for idle when the device is
 * not already in error, explicitly clear OVERLAY_ENABLE (CTRL <- 0x00),
 * then always restore Bank 0. */
static WOZ_FPGA_UNUSED WOZ_FPGA_LC void woz_fpga_shutdown(woz_fpga_t *d)
{
    /* Caller passes an attached device with a valid bus.  wzfpga_enter
     * selects Bank 2, then polls idle only when !d->error. */
    (void)wzfpga_enter(d, 0);
    wzfpga_wr_cold(d->bus, WZFPGA_REG_CTRL, 0x00u);
    woz_fpga_restore_bank0(d);
}

#endif /* MAUX_WOZ_FPGA_H */
