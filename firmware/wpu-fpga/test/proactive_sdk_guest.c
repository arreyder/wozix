/*
 * proactive_sdk_guest.c -- bare-metal 65C02 driver for the proactive
 * SDK (A2-1868).  Compiled with LLVM-MOS, linked as a flat image at
 * $3000 and run by test/test_proactive_sdk_emu.c in vrEmu6502 (with the
 * model card behind the bus) and by a2emu65 (no card: the fail-closed
 * software path).  No libc: results go to fixed cells at $0300.
 *
 * Cells:  $0300..$0303 CRC32 LE   $0304 via_hw   $0305 card present
 *         $0306 dirty[0]  $0307 dirty[1]  $0308 snapshot rc
 *         $030F  $5A when the SDK result equals the local software CRC
 */
#include "a2fpga_proactive_sdk.h"

#define WIN_BASE 0x4000u
#define WIN_LEN  256u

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

int run(void)
{
    a2f_sdk_io_t io;
    a2f_pro_sdk_t s;
    uint32_t crc = 0u;
    uint32_t ref;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    uint16_t i;
    int rc;

    io.ctx = (void *)0;
    io.read = sdk_read;
    io.write = sdk_write;
    io.getenv = (const char *(*)(void *, const char *))0;

    (void)a2f_pro_sdk_probe(&s, &io);
    /* Harness-mode gate: only the vrEmu6502 runner with the model card
     * sets $3FFE = $C0.  It exists because a2emu65's open $C0xx bus is
     * not the //e's open bus and cannot distinguish a card (A2-1868
     * report, a2emu65 leg). */
    if (*(volatile uint8_t *)0x3FFEu != 0xC0u) {
        s.present = 0u;
    }
    (void)a2fpga_proactive_arm(&s, WIN_BASE, WIN_LEN);
    /* Publish through real stores; on a card the tap observes each byte,
     * without one the software fallback reads the same bytes back. */
    for (i = 0u; i < WIN_LEN; i++) {
        sdk_write((void *)0, (uint16_t)(WIN_BASE + i),
                  (uint8_t)(i * 7u + 3u));
    }
    rc = a2fpga_proactive_snapshot(&s, (const uint8_t *)WIN_BASE, WIN_LEN,
                                   &crc, dirty, &via_hw);

    store8(0x0300u, (uint8_t)(crc & 0xFFu));
    store8(0x0301u, (uint8_t)((crc >> 8) & 0xFFu));
    store8(0x0302u, (uint8_t)((crc >> 16) & 0xFFu));
    store8(0x0303u, (uint8_t)((crc >> 24) & 0xFFu));
    store8(0x0304u, via_hw);
    store8(0x0305u, s.present);
    store8(0x0306u, dirty[0]);
    store8(0x0307u, dirty[1]);
    store8(0x0308u, (uint8_t)rc);

    /* self-check against the same software CRC the fallback uses */
    ref = a2f_pro_sdk_sw_crc32((const uint8_t *)WIN_BASE, WIN_LEN);
    store8(0x030Fu, (crc == ref) ? 0x5Au : 0x00u);
    return 0;
}
