/*
 * proactive_chain_guest.c -- bare-metal 65C02 sequential-read chain
 * benchmark for the A2FPGA proactive SDK (A2-3771).
 *
 * Models the Wozix filesystem read pattern: one 512-byte RAM buffer is
 * refilled once per disk block (8 x 512 B = 4 KiB total).  The first
 * block uses a2fpga_proactive_arm(); each later refill uses
 * a2fpga_proactive_arm_continue() and then publishes 512 bytes through
 * ordinary 65C02 stores.  The runner measures the whole guest in
 * vrEmu6502 and checks the cumulative CRC/reducers/TOTAL against an
 * independent host oracle, so the I/O transport path can be compared
 * without touching any real card.
 *
 * Cells:  $0300..$0303 CRC32 LE   $0304 via_hw   $0305 card present
 *         $0306..$0309 TOTAL LE   $030A dirty[0]  $030B block count
 *         $030F $5A when every SDK call returned OK, else $00
 */
#include "a2fpga_proactive_sdk.h"

#define WIN_BASE 0x4000u
#define BLK_LEN  512u
#ifndef A2FPGA_CHAIN_BLOCKS
#define A2FPGA_CHAIN_BLOCKS 8u
#endif
#define NBLOCKS  A2FPGA_CHAIN_BLOCKS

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

static void store8(uint16_t addr, uint8_t v)
{
    *(volatile uint8_t *)addr = v;
}

static uint8_t next_byte(uint8_t v)
{
    return (uint8_t)((uint8_t)(v << 1) ^ (uint8_t)(v >> 7) ^ 0x3Du);
}

int run(void)
{
    a2f_sdk_io_t io;
    a2f_pro_sdk_t s;
    uint32_t crc = 0u;
    uint32_t total = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    uint8_t ok = 1u;
    uint8_t v = 1u;
    uint16_t i;
    uint8_t b;

    io.ctx = (void *)0;
    io.read = sdk_read;
    io.write = sdk_write;
    io.getenv = (const char *(*)(void *, const char *))0;

    (void)a2f_pro_sdk_probe(&s, &io);
    if (*(volatile uint8_t *)0x3FFEu != 0xC0u) {
        s.present = 0u;
    }
    if (a2fpga_proactive_arm(&s, WIN_BASE, BLK_LEN) != A2F_PRO_SDK_OK) {
        ok = 0u;
    }
    for (b = 0u; b < NBLOCKS && ok != 0u; b++) {
        if (b != 0u &&
            a2fpga_proactive_arm_continue(&s, WIN_BASE, BLK_LEN) !=
                A2F_PRO_SDK_OK) {
            ok = 0u;
            break;
        }
        for (i = 0u; i < BLK_LEN; i++) {
            *(volatile uint8_t *)(WIN_BASE + i) = v;
            v = next_byte(v);
        }
    }
    if (a2fpga_proactive_snapshot(&s, (const uint8_t *)WIN_BASE, BLK_LEN,
                                  &crc, dirty, &via_hw) != A2F_PRO_SDK_OK) {
        ok = 0u;
    }
    if (a2f_pro_sdk_total(&s, &total) != A2F_PRO_SDK_OK) {
        ok = 0u;
    }

    store8(0x0300u, (uint8_t)(crc & 0xFFu));
    store8(0x0301u, (uint8_t)((crc >> 8) & 0xFFu));
    store8(0x0302u, (uint8_t)((crc >> 16) & 0xFFu));
    store8(0x0303u, (uint8_t)((crc >> 24) & 0xFFu));
    store8(0x0304u, via_hw);
    store8(0x0305u, s.present);
    store8(0x0306u, (uint8_t)(total & 0xFFu));
    store8(0x0307u, (uint8_t)((total >> 8) & 0xFFu));
    store8(0x0308u, (uint8_t)((total >> 16) & 0xFFu));
    store8(0x0309u, (uint8_t)((total >> 24) & 0xFFu));
    store8(0x030Au, dirty[0]);
    store8(0x030Bu, NBLOCKS);
    store8(0x030Fu, ok ? 0x5Au : 0x00u);
    return 0;
}
