/*
 * proactive_sdk_guest_trace.c -- A2-1889 bare-metal 65C02 parity driver.
 *
 * Replays the A2-1885 held-out trace (shared LCG, seed 0x1885) through
 * the real SDK object code into the model card behind the vrEmu6502
 * harness, then reads the streamed CRC and the counter registers back
 * through the same decode path.  Results go to fixed cells at $0300 so
 * test/test_proactive_sdk_emu.c (trace mode) can compare them with the
 * generator's expectations -- the same expectations the RTL throughput
 * tb matched, closing the HOST <-> RTL <-> EMU parity chain.
 *
 * Cells: $0300 CRC32 LE, $0304 moved, $0308 hits, $030C range,
 *        $0310 drops, $0314 fifo, $0315 status, $0316 counters rc,
 *        $0317 query rc, $031F $5A when the CRC equals the local
 *        streaming software CRC.
 */
#include "a2fpga_proactive_sdk.h"
#include "a2fpga_proactive_trace.h"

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

static void store32(uint16_t addr, uint32_t v)
{
    store8(addr, (uint8_t)(v & 0xFFu));
    store8((uint16_t)(addr + 1u), (uint8_t)((v >> 8) & 0xFFu));
    store8((uint16_t)(addr + 2u), (uint8_t)((v >> 16) & 0xFFu));
    store8((uint16_t)(addr + 3u), (uint8_t)((v >> 24) & 0xFFu));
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

int run(void)
{
    a2f_sdk_io_t io;
    a2f_pro_sdk_t s;
    a2f_pro_trace_t t;
    a2f_pro_sdk_counters_t cnt;
    uint32_t crc = 0u;
    uint32_t sw = 0xFFFFFFFFu;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint16_t addr;
    uint8_t data;
    int c_rc;
    int q_rc;

    io.ctx = (void *)0;
    io.read = sdk_read;
    io.write = sdk_write;
    io.getenv = (const char *(*)(void *, const char *))0;

    (void)a2f_pro_sdk_probe(&s, &io);
    if (*(volatile uint8_t *)0x3FFEu != 0xC0u) {
        s.present = 0u;
    }
    (void)a2fpga_proactive_arm(&s, A2F_PRO_TRACE_WIN_BASE,
                               A2F_PRO_TRACE_WIN_LEN);

    a2f_pro_trace_begin(&t);
    while (a2f_pro_trace_next(&t, &addr, &data) != 0) {
        sdk_write((void *)0, addr, data);
        /* A2-1893: fold only the bytes the armed window sees; the tape's
         * out-of-window writes must not enter the software reference. */
        if (addr >= A2F_PRO_TRACE_WIN_BASE &&
            addr < (uint16_t)(A2F_PRO_TRACE_WIN_BASE + A2F_PRO_TRACE_WIN_LEN)) {
            sw = sw_step(sw, data);
        }
    }
    sw ^= 0xFFFFFFFFu;

    c_rc = a2f_pro_sdk_counters(&s, &cnt);
    q_rc = a2fpga_proactive_query(&s, &crc, dirty);

    store32(0x0300u, crc);
    store32(0x0304u, cnt.moved);
    store32(0x0308u, cnt.hits);
    store32(0x030Cu, cnt.range);
    store32(0x0310u, cnt.drops);
    store8(0x0314u, cnt.fifo);
    store8(0x0315u, cnt.status);
    store8(0x0316u, (uint8_t)c_rc);
    store8(0x0317u, (uint8_t)q_rc);
    store8(0x031Fu, (crc == sw) ? 0x5Au : 0x00u);
    return 0;
}
