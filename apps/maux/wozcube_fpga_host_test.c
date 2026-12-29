/* wozcube_fpga_host_test.c -- A2-4229 host oracle for the Slot-4 FPGA
 * raster backend (woz_fpga.h + wozcube_fpga.h) against the exact
 * Config 2 / Discovery v2 contract (ac6a147d a2fpga_raster.v).
 *
 * Mock device: $C0C0-$C0CF window, $C0CF bank select (0 passive /
 * 2 raster), indexed CAP_SEL/CAP_DATA table built from a configurable
 * geometry (280x192 Config 2, synthetic 128x120 and 320x200), direct
 * ID/CAP_ABI/TARGET/RING_AW/FB_FORMAT mirrors, and countdown BUSY /
 * SWAP_PENDING / ERR status. Writes to Bank-2 parameter registers while
 * BUSY/SWAP_PENDING or while bank != 2 are hard protocol violations.
 * Every bus access and CTRL write is logged so bank-restore, CLEAR/
 * DRAW_LINE (9-bit X in CTRL[5:4]), SWAP_ON_VBLANK and overlay-off
 * shutdown sequences are pinned.
 *
 * Modes: (none) full suite -> WOZCUBE_FPGA_HOST PASS; exit 1 on failure.
 * Env: WOZIX_NO_OFFLOAD is exercised internally (zero bus accesses);
 * WOZIX_OFFLOAD_TRACE is exercised by the harness via stderr.
 */
#define WOZCUBE_FPGA_NO_WEAK_MMIO 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

#include "wozcube_fpga.h"
#include "wozcube_geom.h"

typedef struct {
    int present;          /* card responds at all */
    int enable_raster;    /* ENABLE_RASTER=1 (else reads float 0) */
    uint8_t id, cap_abi_direct, cap_abi_indexed;
    uint8_t target_class, ring_aw, sig_w, sig_p;
    uint16_t fb_w, fb_h, fb_stride;
    uint8_t fb_bpp, double_buf, fb_flags, feature_lo;
    uint8_t bank, cap_sel;
    uint8_t regs[16];
    unsigned busy_ticks, swap_ticks;
    uint8_t busy_forever, swap_forever, err_sticky;
    unsigned bus_accesses, ctrl_n;
    uint8_t ctrl_log[512];
    uint8_t x_log[512][4]; /* X0,Y0,X1,Y1 low bytes latched per DRAW */
    unsigned draw_n;
    uint8_t bank_writes[32];
    unsigned bank_write_n;
} mock_t;

static mock_t M;
static unsigned g_mock_violations;
#define MOCK_BUSY_TICKS 3u
#define MOCK_SWAP_TICKS 3u

static void mock_reset(void)
{
    memset(&M, 0, sizeof M);
    M.present = 1;
    M.enable_raster = 1;
    M.id = 0x52u;
    M.cap_abi_direct = 2u;
    M.cap_abi_indexed = 2u;
    M.target_class = 1u;
    M.ring_aw = 10u;
    M.sig_w = (uint8_t)'W';
    M.sig_p = (uint8_t)'P';
    M.fb_w = 280u; M.fb_h = 192u; M.fb_stride = 36u;
    M.fb_bpp = 1u; M.double_buf = 1u; M.fb_flags = 0x0Fu; M.feature_lo = 1u;
}

static uint8_t mock_cap_data(uint8_t idx)
{
    switch (idx) {
    case 0x00: return M.cap_abi_indexed;
    case 0x01: return M.target_class;
    case 0x02: return (uint8_t)M.fb_w;
    case 0x03: return (uint8_t)(M.fb_w >> 8);
    case 0x04: return (uint8_t)M.fb_h;
    case 0x05: return (uint8_t)(M.fb_h >> 8);
    case 0x06: return M.fb_bpp;
    case 0x07: return M.double_buf;
    case 0x08: return M.ring_aw;
    case 0x09: return M.feature_lo;
    case 0x0A: return 0u;
    case 0x0B: return M.sig_w;
    case 0x0C: return M.sig_p;
    case 0x0D: return M.fb_flags;
    case 0x0E: return (uint8_t)M.fb_stride;
    case 0x0F: return (uint8_t)(M.fb_stride >> 8);
    case 0x10: return 1u;
    case 0x11: return 0u;
    default: return 0u;
    }
}

static int mock_is_busy(void)
{
    return M.busy_forever != 0u || M.busy_ticks != 0u;
}

static int mock_swap_pending(void)
{
    return M.swap_forever != 0u || M.swap_ticks != 0u;
}

static uint8_t mock_status(void)
{
    uint8_t st = 0u;
    if (M.err_sticky) st |= WZFPGA_ST_ERR;
    if (M.busy_forever) {
        st |= WZFPGA_ST_BUSY;
    } else if (M.busy_ticks) {
        st |= WZFPGA_ST_BUSY;
        M.busy_ticks--;
    }
    if (M.swap_forever) {
        st |= WZFPGA_ST_SWAP_PENDING;
    } else if (M.swap_ticks) {
        st |= WZFPGA_ST_SWAP_PENDING;
        M.swap_ticks--;
    }
    if (M.regs[WZFPGA_REG_CTRL] & WZFPGA_CTRL_OVERLAY)
        st |= WZFPGA_ST_OVERLAY;
    return st;
}

uint8_t wozcube_fpga_mmio_read(uint16_t addr)
{
    uint8_t off;
    M.bus_accesses++;
    if (addr < 0xC0C0u || addr > 0xC0CFu) return 0u;
    off = (uint8_t)(addr - 0xC0C0u);
    if (!M.present || !M.enable_raster || M.bank != 2u) return 0u;
    switch (off) {
    case WZFPGA_REG_CTRL: return (uint8_t)(M.regs[off] & 0x08u);
    case WZFPGA_REG_STATUS: return mock_status();
    case WZFPGA_REG_ID: return M.id;
    case WZFPGA_REG_CAPS: return 0x07u;
    case WZFPGA_REG_CAP_DATA: return mock_cap_data(M.cap_sel);
    case WZFPGA_REG_CAP_ABI: return M.cap_abi_direct;
    case WZFPGA_REG_TARGET: return M.target_class;
    case WZFPGA_REG_RING_AW: return M.ring_aw;
    case WZFPGA_REG_FB_FORMAT: return (uint8_t)(M.fb_bpp & 0x0Fu);
    default: return M.regs[off];
    }
}

void wozcube_fpga_mmio_write(uint16_t addr, uint8_t val)
{
    uint8_t off;
    M.bus_accesses++;
    if (addr < 0xC0C0u || addr > 0xC0CFu) return;
    off = (uint8_t)(addr - 0xC0C0u);
    if (off == 0x0Fu) {
        M.bank = val;
        if (M.bank_write_n < sizeof M.bank_writes)
            M.bank_writes[M.bank_write_n++] = val;
        return;
    }
    if (!M.present || !M.enable_raster) return;
    if (M.bank != 2u) {
        g_mock_violations++;
        fprintf(stderr, "MOCK VIOLATION: reg %02x=%02x while bank=%u\n",
                off, val, M.bank);
        return;
    }
    if (off >= WZFPGA_REG_X0 && off <= WZFPGA_REG_COLOR &&
        (mock_is_busy() || mock_swap_pending())) {
        g_mock_violations++;
        fprintf(stderr, "MOCK VIOLATION: param %02x=%02x while busy/swap\n",
                off, val);
        return;
    }
    if (off == WZFPGA_REG_CTRL &&
        (val & (WZFPGA_CTRL_CLEAR | WZFPGA_CTRL_DRAW | WZFPGA_CTRL_SWAP)) &&
        (mock_is_busy() || mock_swap_pending())) {
        g_mock_violations++;
        fprintf(stderr, "MOCK VIOLATION: ctrl %02x while busy/swap\n", val);
        return;
    }
    M.regs[off] = val;
    if (off == WZFPGA_REG_CAP_SEL) M.cap_sel = val;
    if (off == WZFPGA_REG_CTRL) {
        if (M.ctrl_n < sizeof M.ctrl_log) M.ctrl_log[M.ctrl_n++] = val;
        if (val & WZFPGA_CTRL_DRAW) {
            if (M.draw_n < 512u) {
                memcpy(M.x_log[M.draw_n], &M.regs[WZFPGA_REG_X0], 4);
                M.draw_n++;
            }
            M.busy_ticks = MOCK_BUSY_TICKS;
        }
        if (val & WZFPGA_CTRL_CLEAR) M.busy_ticks = MOCK_BUSY_TICKS;
        if (val & WZFPGA_CTRL_SWAP) M.swap_ticks = MOCK_SWAP_TICKS;
    }
}

static int g_fail;
static unsigned long g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static int bank_restored(void)
{
    return M.bank_write_n > 0 &&
           M.bank_writes[M.bank_write_n - 1] == 0u && M.bank == 0u;
}

static void probe_cases(void)
{
    woz_fpga_caps_t caps;
    int r;

    /* Config 2 exact: 280x192, ABI 2, stride 36, flags 0x0F, ring 10. */
    mock_reset();
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_OK, "config2 probe r=%d", r);
    CHECK(caps.fb_w == 280u && caps.fb_h == 192u && caps.fb_stride == 36u,
          "config2 geom %u %u %u", caps.fb_w, caps.fb_h, caps.fb_stride);
    CHECK(caps.fb_bpp == 1u && caps.fb_flags == 0x0Fu && caps.double_buf == 1u,
          "config2 bpp/flags %u %u", caps.fb_bpp, caps.fb_flags);
    CHECK(caps.fpga_abi == 2u && caps.fpga_target_class == 1u &&
          caps.ring_aw == 10u, "config2 abi/target/ring %u %u %u",
          caps.fpga_abi, caps.fpga_target_class, caps.ring_aw);
    CHECK(bank_restored(), "config2 bank0 restore");

    /* Synthetic geometries: zero hardcoded width/height. */
    mock_reset(); M.fb_w = 128u; M.fb_h = 120u; M.fb_stride = 16u;
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_OK && caps.fb_w == 128u && caps.fb_h == 120u,
          "synthetic 128x120 r=%d %u %u", r, caps.fb_w, caps.fb_h);
    mock_reset(); M.fb_w = 320u; M.fb_h = 200u; M.fb_stride = 40u;
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_OK && caps.fb_w == 320u && caps.fb_h == 200u,
          "synthetic 320x200 r=%d %u %u", r, caps.fb_w, caps.fb_h);
    CHECK(bank_restored(), "synthetic bank0 restore");

    /* Fail-closed: absent, bypass, bad ID, bad direct/indexed ABI, bad
     * signature, bad flags. Bank 0 restore on every touched exit. */
    mock_reset(); M.present = 0;
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_ERR_ABSENT && caps.fb_w == 0u, "absent r=%d", r);
    CHECK(bank_restored(), "absent bank0 restore");
    mock_reset(); M.enable_raster = 0;
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_ERR_ABSENT && bank_restored(), "bypass r=%d", r);
    mock_reset(); M.id = 0x00u;
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_ERR_ABSENT && bank_restored(), "bad id r=%d", r);
    mock_reset(); M.cap_abi_direct = 1u;
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_ERR_ABI && bank_restored(), "direct abi r=%d", r);
    mock_reset(); M.cap_abi_indexed = 1u;
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_ERR_ABI && bank_restored(), "indexed abi r=%d", r);
    mock_reset(); M.sig_w = (uint8_t)'X';
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_ERR_ABI && bank_restored(), "bad sig r=%d", r);
    mock_reset(); M.fb_flags = 0x03u;
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_ERR_CAPS && bank_restored(), "bad flags r=%d", r);
    mock_reset(); M.fb_stride = 20u; /* < (280+7)/8 = 35 */
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    CHECK(r == WZFPGA_ERR_CAPS && bank_restored(), "bad stride r=%d", r);

    /* WOZIX_NO_OFFLOAD=1: zero bus accesses. */
    mock_reset();
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    r = woz_fpga_probe(&wc_fpga_bus, &caps);
    unsetenv("WOZIX_NO_OFFLOAD");
    CHECK(r == WZFPGA_ERR_NO_OFFLOAD, "no_offload r=%d", r);
    CHECK(M.bus_accesses == 0u, "no_offload bus accesses %u", M.bus_accesses);
}

static void backend_cases(void)
{
    wz_caps_t wc;
    int r;

    mock_reset();
    r = wozcube_fpga_prepare();
    CHECK(r == WZFPGA_OK && wc_fpga_prepared, "prepare r=%d", r);
    CHECK(wozcube_fpga_backend.width == 280u &&
          wozcube_fpga_backend.height == 192u, "backend dims %u %u",
          wozcube_fpga_backend.width, wozcube_fpga_backend.height);
    CHECK(bank_restored(), "prepare bank0 restore");
    CHECK(wzInit(&wozcube_fpga_backend, NULL, "swap-vblank") == WZ_OK, "wzInit");
    wzGetCaps(&wc);
    CHECK(wc.fb_w == 280u && wc.fb_h == 192u && wc.fb_bpp == 1u &&
          wc.fb_flags == 0x0Fu && wc.fpga_abi == 2u && wc.fpga_target_class == 1u,
          "wz caps %u %u bpp%u flags%u abi%u tgt%u", wc.fb_w, wc.fb_h,
          wc.fb_bpp, wc.fb_flags, wc.fpga_abi, wc.fpga_target_class);
    CHECK(wzViewport(280u, 192u, 1u, 1u) == WZ_OK, "viewport");

    /* Frame: CLEAR, busy countdown, 9-bit X draws (256..279), clamp,
     * trivial off-screen reject, SWAP countdown, overlay-off shutdown. */
    M.ctrl_n = 0; M.draw_n = 0;
    wozcube_fpga_begin();
    CHECK(M.bank == 2u, "begin holds bank2");
    CHECK(M.busy_ticks != 0u, "CLEAR sets BUSY countdown");
    wozcube_fpga_draw_edge(256, 10, 279, 20, 0);
    CHECK(M.busy_ticks == MOCK_BUSY_TICKS, "DRAW sets BUSY countdown");
    wozcube_fpga_draw_edge(-20, 5, 300, 5, 0);   /* clamped crossing */
    wozcube_fpga_draw_edge(-50, -50, -10, -10, 0); /* trivial reject left/top */
    wozcube_fpga_draw_edge(300, -5, 400, 10, 0);   /* trivial reject right */
    wozcube_fpga_draw_edge(10, 200, 20, 250, 0);   /* trivial reject bottom */
    r = wozcube_fpga_end();
    CHECK(r == WZFPGA_OK, "end r=%d", r);
    CHECK(bank_restored(), "end bank0 restore");
    CHECK(M.swap_ticks != 0u, "SWAP sets SWAP_PENDING countdown");
    CHECK(M.ctrl_n == 4u, "ctrl count %u", M.ctrl_n);
    CHECK(M.ctrl_log[0] == (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_CLEAR),
          "clear ctrl %02x", M.ctrl_log[0]);
    CHECK(M.ctrl_log[1] == (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_DRAW |
                            WZFPGA_CTRL_X0_HI | WZFPGA_CTRL_X1_HI),
          "9bit ctrl %02x", M.ctrl_log[1]);
    CHECK(M.ctrl_log[2] == (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_DRAW |
                            WZFPGA_CTRL_X1_HI), "clamp-x1 ctrl %02x", M.ctrl_log[2]);
    CHECK(M.ctrl_log[3] == (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_SWAP),
          "swap ctrl %02x", M.ctrl_log[3]);
    CHECK(M.draw_n == 2u, "draw count %u", M.draw_n);
    CHECK(M.x_log[0][0] == 0u && M.x_log[0][1] == 10u &&
          M.x_log[0][2] == 23u && M.x_log[0][3] == 20u,
          "9bit low bytes %u %u %u %u", M.x_log[0][0], M.x_log[0][1],
          M.x_log[0][2], M.x_log[0][3]);
    CHECK(M.x_log[1][0] == 0u && M.x_log[1][2] == 23u,
          "clamp crossing %u..%u", M.x_log[1][0], M.x_log[1][2]);
    CHECK((M.regs[WZFPGA_REG_CTRL] & WZFPGA_CTRL_OVERLAY) != 0u,
          "OVERLAY set before shutdown ctrl=%02x", M.regs[WZFPGA_REG_CTRL]);
    wozcube_fpga_shutdown();
    CHECK(!wc_fpga_prepared && bank_restored(), "shutdown");
    CHECK((M.regs[WZFPGA_REG_CTRL] & WZFPGA_CTRL_OVERLAY) == 0u,
          "shutdown clears OVERLAY_ENABLE ctrl=%02x", M.regs[WZFPGA_REG_CTRL]);
    CHECK(M.bank == 0u, "shutdown leaves bank0");
    CHECK(M.bank_write_n >= 2u &&
          M.bank_writes[M.bank_write_n - 2u] == WZFPGA_BANK_RASTER &&
          M.bank_writes[M.bank_write_n - 1u] == WZFPGA_BANK_PASSIVE,
          "shutdown selects bank2 then restores bank0");
    CHECK(M.ctrl_log[M.ctrl_n - 1u] == 0u, "shutdown CTRL=0");

    /* Synthetic geometry through the backend: width follows discovery. */
    mock_reset(); M.fb_w = 128u; M.fb_h = 120u; M.fb_stride = 16u;
    r = wozcube_fpga_prepare();
    CHECK(r == WZFPGA_OK && wozcube_fpga_backend.width == 128u &&
          wozcube_fpga_backend.height == 120u, "synth prepare r=%d w=%u", r,
          wozcube_fpga_backend.width);
    CHECK(wzInit(&wozcube_fpga_backend, NULL, "swap-vblank") == WZ_OK, "synth init");
    CHECK(wzViewport(128u, 120u, 1u, 1u) == WZ_OK, "synth viewport");
    M.ctrl_n = 0; M.draw_n = 0;
    wozcube_fpga_begin();
    wozcube_fpga_draw_edge(-20, 50, 200, 50, 0);
    wozcube_fpga_draw_edge(200, 200, 300, 300, 0); /* trivial reject */
    CHECK(wozcube_fpga_end() == WZFPGA_OK, "synth end");
    CHECK(M.draw_n == 1u && M.x_log[0][0] == 0u && M.x_log[0][1] == 50u &&
          M.x_log[0][2] == 127u && M.x_log[0][3] == 50u,
          "synth clamp %u %u %u %u", M.x_log[0][0], M.x_log[0][1],
          M.x_log[0][2], M.x_log[0][3]);
    CHECK((M.ctrl_log[1] & (WZFPGA_CTRL_X0_HI | WZFPGA_CTRL_X1_HI)) == 0u,
          "synth no 9bit %02x", M.ctrl_log[1]);
    wozcube_fpga_shutdown();
    CHECK((M.regs[WZFPGA_REG_CTRL] & WZFPGA_CTRL_OVERLAY) == 0u &&
          M.bank == 0u, "synth shutdown clears overlay bank0");

    /* Forced prepare fails closed with a reason when absent. */
    mock_reset(); M.present = 0;
    r = wozcube_fpga_prepare();
    CHECK(r == WZFPGA_ERR_ABSENT, "absent prepare r=%d", r);
    CHECK(strcmp(wozcube_fpga_reason(), "FPGA_ABSENT") == 0, "absent reason %s",
          wozcube_fpga_reason());
    CHECK(bank_restored(), "absent prepare bank0");
}

static void protocol_cases(void)
{
    int r;

    /* TEST-01: standalone draw_line from Bank 0 must select Bank 2 and
     * wait idle before writing X0/Y0/X1/Y1/COLOR. */
    mock_reset();
    CHECK(wozcube_fpga_prepare() == WZFPGA_OK, "protocol prepare");
    CHECK(M.bank == 0u && wc_fpga_dev.bank == 0u, "protocol starts bank0");
    M.ctrl_n = 0; M.draw_n = 0;
    r = woz_fpga_draw_line(&wc_fpga_dev, 10, 20, 30, 40, 0x0Fu);
    CHECK(r == WZFPGA_OK, "standalone draw r=%d", r);
    CHECK(M.bank == 2u, "standalone draw selected bank2");
    CHECK(M.draw_n == 1u && M.x_log[0][0] == 10u &&
          M.x_log[0][1] == 20u && M.x_log[0][2] == 30u &&
          M.x_log[0][3] == 40u, "standalone draw latched params");
    CHECK(M.busy_ticks != 0u, "standalone draw sets BUSY countdown");
    CHECK(M.ctrl_log[0] == (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_DRAW),
          "standalone draw ctrl %02x", M.ctrl_log[0]);
    r = woz_fpga_end_frame(&wc_fpga_dev);
    CHECK(r == WZFPGA_OK && bank_restored(), "standalone end r=%d", r);
    CHECK(M.swap_ticks != 0u, "standalone end sets SWAP_PENDING countdown");
    r = woz_fpga_begin_frame(&wc_fpga_dev);
    CHECK(r == WZFPGA_OK, "swap-pending begin r=%d", r);
    CHECK(M.swap_ticks == 0u, "begin waited out SWAP_PENDING");
    CHECK(M.ctrl_log[M.ctrl_n - 1u] ==
              (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_CLEAR),
          "begin clear after swap");
    r = woz_fpga_end_frame(&wc_fpga_dev);
    CHECK(r == WZFPGA_OK && bank_restored(), "second end r=%d", r);
    wozcube_fpga_shutdown();
    CHECK((M.regs[WZFPGA_REG_CTRL] & WZFPGA_CTRL_OVERLAY) == 0u &&
          M.bank == 0u, "protocol shutdown clears overlay bank0");

    /* ST_ERR path: STATUS.ERR sets d->error and restores Bank 0; shutdown
     * skips the idle wait but still selects Bank 2 and clears overlay. */
    mock_reset();
    CHECK(wozcube_fpga_prepare() == WZFPGA_OK, "err prepare");
    M.regs[WZFPGA_REG_CTRL] = WZFPGA_CTRL_OVERLAY;
    M.err_sticky = 1u;
    r = woz_fpga_begin_frame(&wc_fpga_dev);
    CHECK(r == WZFPGA_ERR_STATE && wc_fpga_dev.error == 1u,
          "ST_ERR begin r=%d err=%u", r, wc_fpga_dev.error);
    CHECK(bank_restored(), "ST_ERR restores bank0");
    CHECK(M.ctrl_n == 0u, "ST_ERR writes no CTRL");
    wozcube_fpga_shutdown();
    CHECK((M.regs[WZFPGA_REG_CTRL] & WZFPGA_CTRL_OVERLAY) == 0u &&
          M.bank == 0u, "ST_ERR shutdown clears overlay bank0");

    /* Timeout path: BUSY never clears -> WZFPGA_ERR_TIMEOUT. */
    mock_reset();
    CHECK(wozcube_fpga_prepare() == WZFPGA_OK, "timeout prepare");
    M.regs[WZFPGA_REG_CTRL] = WZFPGA_CTRL_OVERLAY;
    M.busy_forever = 1u;
    r = woz_fpga_begin_frame(&wc_fpga_dev);
    CHECK(r == WZFPGA_ERR_TIMEOUT && wc_fpga_dev.error == 1u,
          "timeout begin r=%d err=%u", r, wc_fpga_dev.error);
    CHECK(bank_restored(), "timeout restores bank0");
    CHECK(M.ctrl_n == 0u, "timeout writes no CTRL");
    M.busy_forever = 0u;
    wozcube_fpga_shutdown();
    CHECK((M.regs[WZFPGA_REG_CTRL] & WZFPGA_CTRL_OVERLAY) == 0u &&
          M.bank == 0u, "timeout shutdown clears overlay bank0");

    /* FPGA-04: init installs SIGINT/SIGTERM stop-flag handlers. */
    mock_reset();
    CHECK(wozcube_fpga_prepare() == WZFPGA_OK, "signal prepare");
    CHECK(wzInit(&wozcube_fpga_backend, NULL, "swap-vblank") == WZ_OK,
          "signal init");
    woz_lores_stop_flag = 0;
    CHECK(!wozcube_lores_stop_requested(), "fpga stop flag clear after init");
    CHECK(raise(SIGINT) == 0, "raise SIGINT fpga");
    CHECK(wozcube_lores_stop_requested(), "fpga SIGINT sets stop flag");
    woz_lores_stop_flag = 0;
    CHECK(raise(SIGTERM) == 0, "raise SIGTERM fpga");
    CHECK(wozcube_lores_stop_requested(), "fpga SIGTERM sets stop flag");
    woz_lores_stop_flag = 0;
    wozcube_fpga_shutdown();
    CHECK(!wc_fpga_prepared, "signal shutdown");
}

/* Mesh command-stream parity: CPU geometry through the real facade into
 * the FPGA backend must reproduce, edge for edge and vertex for vertex,
 * the projected wz.pts endpoints (9-bit X, clamped to the discovered
 * 280x192 framebuffer), bracketed by CLEAR ... SWAP_ON_VBLANK, and be
 * deterministic across repeated identical poses. */
static uint8_t saved_ctrl[512];
static uint8_t saved_x[512][4];
static unsigned saved_ctrl_n, saved_draw_n;

static void mesh_one(int mi)
{
    const wpu_geom_mesh_t *m = &wpu_geom_meshes[mi];
    wz_mesh_t h;
    unsigned k, expect_draws;
    int run;

    for (run = 0; run < 2; run++) {
        mock_reset();
        CHECK(wozcube_fpga_prepare() == WZFPGA_OK, "mesh%d prepare", mi);
        CHECK(wzInit(&wozcube_fpga_backend, NULL, "swap-vblank") == WZ_OK,
              "mesh%d init", mi);
        CHECK(wzSetGeometry(WZ_GEOM_CPU) == WZ_OK, "mesh%d cpu geom", mi);
        CHECK(wzViewport(280u, 192u, 1u, 1u) == WZ_OK, "mesh%d viewport", mi);
        h = wzUploadMesh(m->nv, m->v, m->ne, m->e);
        wzLoadIdentity();
        (void)wzRotatex(33u, 1u, 0u, 0u);
        (void)wzRotatex(71u, 0u, 1u, 0u);
        (void)wzRotatex(19u, 0u, 0u, 1u);
        M.ctrl_n = 0; M.draw_n = 0;
        wzClear();
        CHECK(wzDrawMesh(h, WZ_LINES) == WZ_OK, "mesh%d draw", mi);
        wzSwapBuffers();
        expect_draws = (unsigned)m->ne + (unsigned)m->nv;
        CHECK(M.draw_n == expect_draws, "mesh%d draws %u want %u", mi,
              M.draw_n, expect_draws);
        CHECK(M.ctrl_n == expect_draws + 2u, "mesh%d ctrls %u", mi, M.ctrl_n);
        CHECK(M.ctrl_log[0] == (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_CLEAR),
              "mesh%d clear first %02x", mi, M.ctrl_log[0]);
        CHECK(M.ctrl_log[M.ctrl_n - 1] ==
                  (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_SWAP),
              "mesh%d swap last %02x", mi, M.ctrl_log[M.ctrl_n - 1]);
        /* Every DRAW: ctrl is DRAW|(overlay), endpoints equal the
         * clamped wz.pts endpoints, reconstructed 9-bit X < FB_W. */
        for (k = 0; k < expect_draws; k++) {
            const uint8_t *a, *b;
            uint8_t ctrl = M.ctrl_log[1 + k];
            unsigned x0, x1;
            if (k < (unsigned)m->ne) {
                a = wz.pts + 4u * m->e[k][0];
                b = wz.pts + 4u * m->e[k][1];
            } else {
                a = b = wz.pts + 4u * (k - (unsigned)m->ne);
            }
            x0 = (unsigned)(M.x_log[k][0] | ((ctrl & WZFPGA_CTRL_X0_HI) ? 0x100u : 0u));
            x1 = (unsigned)(M.x_log[k][2] | ((ctrl & WZFPGA_CTRL_X1_HI) ? 0x100u : 0u));
            CHECK((ctrl & (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_DRAW)) ==
                      (WZFPGA_CTRL_OVERLAY | WZFPGA_CTRL_DRAW),
                  "mesh%d draw ctrl %02x k%u", mi, ctrl, k);
            CHECK(x0 == (unsigned)(a[0] | ((a[3] & 3u) << 8)) &&
                  (unsigned)M.x_log[k][1] == (unsigned)a[1] &&
                  x1 == (unsigned)(b[0] | ((b[3] & 3u) << 8)) &&
                  (unsigned)M.x_log[k][3] == (unsigned)b[1],
                  "mesh%d endpoints==wz.pts k%u", mi, k);
            CHECK(x0 < 280u && x1 < 280u && M.x_log[k][1] < 192u &&
                  M.x_log[k][3] < 192u, "mesh%d in bounds k%u", mi, k);
            (void)b;
        }
        if (run == 0) {
            saved_ctrl_n = M.ctrl_n; saved_draw_n = M.draw_n;
            memcpy(saved_ctrl, M.ctrl_log, M.ctrl_n);
            memcpy(saved_x, M.x_log, sizeof M.x_log);
        } else {
            CHECK(M.ctrl_n == saved_ctrl_n && M.draw_n == saved_draw_n &&
                  memcmp(M.ctrl_log, saved_ctrl, M.ctrl_n) == 0 &&
                  memcmp(M.x_log, saved_x, sizeof M.x_log) == 0,
                  "mesh%d deterministic stream", mi);
        }
        (void)wzFreeMesh(h);
        wozcube_fpga_shutdown();
        CHECK(bank_restored(), "mesh%d bank0 restore", mi);
    }
}

int main(void)
{
    probe_cases();
    backend_cases();
    protocol_cases();
    mesh_one(0); /* cube */
    mesh_one(2); /* torus32 */
    mesh_one(3); /* mesh64 */
    CHECK(g_mock_violations == 0u, "mock protocol violations %u",
          g_mock_violations);
    printf("WOZCUBE_FPGA_HOST checks=%lu failures=%d\n", g_checks, g_fail);
    if (g_fail) { printf("WOZCUBE_FPGA_HOST FAIL\n"); return 1; }
    printf("WOZCUBE_FPGA_HOST PASS\n");
    return 0;
}
