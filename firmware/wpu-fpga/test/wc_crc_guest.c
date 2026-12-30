/*
 * wc_crc_guest.c -- bare-metal 65C02 production wc -l + CRC-32 guest
 * for the A2FPGA proactive FS snoop (A2-3786).
 *
 * Same 512 B buffer refilled once per FS block (configurable full block
 * count + odd tail).  Each refill publishes the deterministic pattern
 * (3 + 11*block + 37*offset) through ordinary stores.  The passive
 * session runs begin_ex(allow_sw=1) -> continue -> observe -> guarded
 * finish_wc_crc; on a card the observe() calls are no-ops and the
 * hardware copy supplies CRC/NL/TOTAL (via_hw=1); when the runner hides
 * or removes the card the identical image streams every window into the
 * fail-closed software fallback (via_hw=0) and returns the same digest
 * and line count.
 *
 * Cells:  $0300..$0303 CRC32 LE   $0304 via_hw   $0305 card present
 *         $0306..$0309 bytes LE   $030A dirty[0] $030B blocks
 *         $030C..$030D tail LE    $030D..$0310 lines LE (overlap: tail
 *         uses $030C..$030D, lines uses $030E..$0311)
 *         $0312 windows  $0313 sw_mode  $0314 finish rc
 *         $0315 tail_hi  $0316 magic ($5A when every call returned OK)
 * Config: $0330 blocks (1..128), $0331..$0332 tail (0..511 LE).
 */
#include "a2fpga_proactive.h"
#include "a2fpga_proactive_fs.h"

#define WIN_BASE 0x4000u
#define BLK_LEN  512u

static void store8(uint16_t addr, uint8_t v)
{
    *(volatile uint8_t *)addr = v;
}

static void store32(uint16_t addr, uint32_t v)
{
    store8(addr, (uint8_t)(v & 0xFFu));
    store8((uint16_t)(addr + 1u), (uint8_t)((v >> 8) & 0xFFu));
    store8((uint16_t)(addr + 2u), (uint8_t)((v >> 16) & 0xFFu));
    store8((uint16_t)(addr + 3u), (uint8_t)((v >> 24) & 0xFFu));
}

static uint8_t sdk_read(void *ctx, uint16_t addr)
{
    (void)ctx;
    return *(volatile uint8_t *)addr;
}

static void sdk_write(void *ctx, uint16_t addr, uint8_t v)
{
    (void)ctx;
    *(volatile uint8_t *)addr = v;
}

static void guest_irq_lock(void *ctx)
{
    (void)ctx;
    __asm__ __volatile__("sei" ::: "memory");
}

static void guest_irq_unlock(void *ctx)
{
    (void)ctx;
    __asm__ __volatile__("cli" ::: "memory");
}

static void fill_window(uint8_t block, uint16_t len)
{
    uint8_t cur = (uint8_t)((uint8_t)(block * 11u) + 3u);
    volatile uint8_t *dst = (volatile uint8_t *)WIN_BASE;
    uint16_t i;
    for (i = 0u; i < len; i++) {
        dst[i] = cur;
        cur = (uint8_t)(cur + 37u);
    }
}

int run(void)
{
    a2f_sdk_io_t io;
    a2f_pro_sdk_t s;
    a2f_pro_fs_snoop_t ss;
    a2f_pro_fs_wc_crc_t res;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t blocks = *(volatile uint8_t *)0x0330u;
    uint16_t tail = (uint16_t)((uint16_t)(*(volatile uint8_t *)0x0331u) |
                               ((uint16_t)(*(volatile uint8_t *)0x0332u) << 8));
    uint8_t ok = 1u;
    uint8_t b;
    int rc = A2F_PRO_FS_OK;

    if (*(volatile uint8_t *)0x0333u != 0u) {
        /* Fill-only calibration mode: exact same C fill routine without
         * any SDK/session/observe work, so the report can separate snoop
         * setup/retrieval overhead from the shared FS buffer fill. */
        for (b = 0u; b < blocks; b++) {
            fill_window(b, BLK_LEN);
        }
        if (tail != 0u) {
            fill_window(blocks, tail);
        }
        store8(0x030Bu, blocks);
        store8(0x030Cu, (uint8_t)(tail & 0xFFu));
        store8(0x030Du, (uint8_t)((tail >> 8) & 0xFFu));
        store8(0x0316u, 0x5Au);
        return 0;
    }

    io.ctx = (void *)0;
    io.read = sdk_read;
    io.write = sdk_write;
    io.getenv = (const char *(*)(void *, const char *))0;

    res.crc32 = 0u;
    res.lines = 0u;
    res.bytes = 0u;
    res.windows = 0u;
    res.via_hw = 0u;
    res.reserved = 0u;
    dirty[0] = 0u;

    (void)a2f_pro_sdk_probe(&s, &io);
    if (*(volatile uint8_t *)0x3FFEu != 0xC0u) {
        s.present = 0u;
    }
    a2f_pro_fs_snoop_reset(&ss);
    (void)a2f_pro_fs_snoop_set_irq_guard(&ss, guest_irq_lock,
                                         guest_irq_unlock, (void *)0);
    rc = a2f_pro_fs_snoop_begin_ex(&ss, &s, 0x4242u, 0x0Au,
                                   A2F_PRO_BANK_MAIN, WIN_BASE, BLK_LEN, 1u);
    if (rc != A2F_PRO_FS_OK) {
        ok = 0u;
    }
    for (b = 0u; b < blocks && ok != 0u; b++) {
        if (b != 0u) {
            rc = a2f_pro_fs_snoop_continue(&ss, 0x4242u, 0x0Au, WIN_BASE,
                                           BLK_LEN);
            if (rc != A2F_PRO_FS_OK) {
                ok = 0u;
                break;
            }
        }
        fill_window(b, BLK_LEN);
        rc = a2f_pro_fs_snoop_observe(&ss, (const uint8_t *)WIN_BASE,
                                      BLK_LEN);
        if (rc != A2F_PRO_FS_OK) {
            ok = 0u;
            break;
        }
    }
    if (tail != 0u && ok != 0u) {
        rc = a2f_pro_fs_snoop_continue(&ss, 0x4242u, 0x0Au, WIN_BASE, tail);
        if (rc != A2F_PRO_FS_OK) {
            ok = 0u;
        } else {
            fill_window(blocks, tail);
            rc = a2f_pro_fs_snoop_observe(&ss, (const uint8_t *)WIN_BASE,
                                          tail);
            if (rc != A2F_PRO_FS_OK) {
                ok = 0u;
            }
        }
    }
    if (ok != 0u) {
        rc = a2f_pro_fs_snoop_finish_wc_crc(&ss, 0x4242u, 0x0Au, &res,
                                            dirty);
        if (rc != A2F_PRO_FS_OK) {
            ok = 0u;
        }
    }

    store32(0x0300u, res.crc32);
    store8(0x0304u, res.via_hw);
    store8(0x0305u, s.present);
    store32(0x0306u, res.bytes);
    store8(0x030Au, dirty[0]);
    store8(0x030Bu, blocks);
    store8(0x030Cu, (uint8_t)(tail & 0xFFu));
    store8(0x030Du, (uint8_t)((tail >> 8) & 0xFFu));
    store32(0x030Eu, res.lines);
    store8(0x0312u, (uint8_t)res.windows);
    store8(0x0313u, ss.sw_mode);
    store8(0x0314u, (uint8_t)(rc & 0xFF));
    store8(0x0316u, ok ? 0x5Au : 0x00u);
    return 0;
}
