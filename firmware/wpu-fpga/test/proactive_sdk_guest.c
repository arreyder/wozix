/*
 * proactive_sdk_guest.c -- bare-metal 65C02 driver for the proactive
 * SDK (A2-1868; A2-1911 sequential publication contract).
 *
 * Compiled with LLVM-MOS, linked as a flat image at $1000 and run by
 * test/test_proactive_sdk_emu.c in vrEmu6502 (with the model card
 * behind the bus) and by a2emu65 (no card: the fail-closed software
 * path).  No libc: results go to fixed cells at $0300.
 *
 * Cells:  $0300..$0303 CRC32 LE   $0304 via_hw   $0305 card present
 *         $0306 dirty[0]  $0307 dirty[1]  $0308 snapshot rc
 *         $030F  $5A when the SDK result equals the local software CRC
 *         $0318  bitmap of via_hw==1 across the eight A2-1911 negative
 *                sequences (0 = every one fell back to software)
 *         $0319  $5A when every negative fallback CRC matched the local
 *                final-memory software CRC
 *         $031A  number of negative sequences run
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

static uint32_t sw_step(uint32_t state, uint8_t b)
{
    unsigned k;
    state ^= (uint32_t)b;
    for (k = 0u; k < 8u; k++) {
        state = (state & 1u) ? ((state >> 1) ^ 0xEDB88320u) : (state >> 1);
    }
    return state;
}

static void pub_byte(uint16_t base, uint16_t off, uint8_t v)
{
    sdk_write((void *)0, (uint16_t)(base + off), v);
}

static void reg_write(uint8_t idx, uint8_t v)
{
    sdk_write((void *)0, (uint16_t)(0xC0CCu), idx);
    sdk_write((void *)0, (uint16_t)(0xC0CDu), v);
}

/* A2-1911: one unsupported sequence; the snapshot must fall back and its
 * CRC must equal the local software CRC of the final memory. */
static void neg_run(a2f_pro_sdk_t *s, uint8_t deviation, uint8_t *bitmap,
                    uint8_t *crc_ok)
{
    uint16_t base = (uint16_t)(0x4100u + (uint16_t)(deviation * 0x40u));
    uint16_t len = 4u;
    uint32_t crc = 0u;
    uint32_t sw = 0xFFFFFFFFu;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via = 0u;
    uint16_t i;
    int rc;

    (void)a2fpga_proactive_arm(s, base, len);
    switch (deviation) {
    case 0: /* zero writes */
        break;
    case 1: /* partial stream */
        for (i = 0u; i < (uint16_t)(len - 1u); i++) {
            pub_byte(base, i, (uint8_t)(0x10u + i));
        }
        break;
    case 2: /* duplicate + hole, identical total count */
        pub_byte(base, 0u, 0x10u);
        pub_byte(base, 1u, 0x11u);
        pub_byte(base, 1u, 0x12u);
        pub_byte(base, 3u, 0x13u);
        break;
    case 3: /* out-of-order */
        pub_byte(base, 0u, 0x10u);
        pub_byte(base, 2u, 0x12u);
        pub_byte(base, 1u, 0x11u);
        pub_byte(base, 3u, 0x13u);
        break;
    case 4: /* overwrite after publication */
        for (i = 0u; i < len; i++) {
            pub_byte(base, i, (uint8_t)(0x10u + i));
        }
        pub_byte(base, 0u, 0x99u);
        break;
    case 5: /* the same address in another bank */
        pub_byte(base, 0u, 0x10u);
        (void)a2fpga_proactive_bank(s, 1u);
        break;
    case 6: /* stale / reused generation tag */
        for (i = 0u; i < len; i++) {
            pub_byte(base, i, (uint8_t)(0x10u + i));
        }
        reg_write(0x0Au, (uint8_t)(s->gen + 1u)); /* A2F_PRO_REG_GEN */
        break;
    default: /* 7: mutation interleaving a multi-byte readback */
        for (i = 0u; i < len; i++) {
            pub_byte(base, i, (uint8_t)(0x10u + i));
        }
        reg_write((uint8_t)(0x0Cu | 0x80u), 0u); /* start CRC burst */
        (void)sdk_read((void *)0, (uint16_t)(0xC0CDu)); /* byte 0 */
        pub_byte(base, 0u, 0x99u); /* mutation between bytes */
        break;
    }

    rc = a2fpga_proactive_snapshot(s, (const uint8_t *)base, len, &crc,
                                   dirty, &via);
    /* independent fallback oracle: the final memory of this window */
    sw = 0xFFFFFFFFu;
    for (i = 0u; i < len; i++) {
        sw = sw_step(sw, *(volatile uint8_t *)(base + i));
    }
    sw ^= 0xFFFFFFFFu;
    if (via != 0u) {
        *bitmap |= (uint8_t)(1u << deviation);
    }
    if (rc != A2F_PRO_SDK_OK || crc != sw) {
        *crc_ok = 0u;
    }
    (void)a2fpga_proactive_bank(s, 0u); /* restore the pinned main RAM */
}

int run(void)
{
    a2f_sdk_io_t io;
    a2f_pro_sdk_t s;
    uint32_t crc = 0u;
    uint32_t ref;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    uint8_t neg_bitmap = 0u;
    uint8_t neg_crc_ok = 1u;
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

    /* A2-1911: the eight unsupported sequences on the real 65C02 path */
    for (i = 0u; i < 8u; i++) {
        neg_run(&s, (uint8_t)i, &neg_bitmap, &neg_crc_ok);
    }
    store8(0x0318u, neg_bitmap);
    store8(0x0319u, neg_crc_ok ? 0x5Au : 0x00u);
    store8(0x031Au, 8u);
    return 0;
}
