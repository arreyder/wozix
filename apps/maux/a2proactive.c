/*
 * a2proactive -- A2FPGA proactive engine client (A2-1868, GitHub #19).
 *
 * Publishes a 256-byte buffer through normal 65C02 stores into an armed
 * window and prints the streamed CRC32 + dirty bitmap.  With the card
 * present the result comes from the bus-observed engine (already
 * computed when the tool asks); without a card -- the normal case on a
 * stock //e -- a2fpga_proactive_snapshot() recomputes identically in
 * software, so the tool is always usable and reports which path ran.
 *
 * Uses the maux userland transport (a2fpga_maux.h), which keeps the
 * process's own RAM mapping while still reading the real card window.
 */
#include <stdint.h>
#include <stdio.h>

#include "a2fpga_maux.h"
#include "a2fpga_proactive_sdk.h"

static uint8_t buf[256];

int main(void)
{
    a2f_sdk_io_t io;
    a2f_pro_sdk_t s;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via_hw = 0u;
    uint16_t base = (uint16_t)(uintptr_t)buf;
    unsigned i;
    int armed;

    a2f_maux_io_init(&io);
    if (a2f_pro_sdk_probe(&s, &io) != 0) {
        printf("a2proactive: transport init failed\n");
        return 1;
    }
    if (!s.present) {
        printf("a2proactive: card absent (EXT_IDX != %02x) -- software\n",
               A2F_PRO_SDK_ID);
    }
    armed = (a2fpga_proactive_arm(&s, base, (uint16_t)sizeof(buf)) ==
             A2F_PRO_SDK_OK);
    if (!armed) {
        printf("a2proactive: ARM refused (window %04x..%04x) -- software\n",
               base, (unsigned)(base + sizeof(buf) - 1u));
    }

    /* publish: each store is a real bus write the tap can observe */
    for (i = 0u; i < sizeof(buf); i++) {
        ((volatile uint8_t *)buf)[i] = (uint8_t)(i * 7u + 3u);
    }

    if (a2fpga_proactive_snapshot(&s, buf, (uint16_t)sizeof(buf), &crc,
                                  dirty, &via_hw) != A2F_PRO_SDK_OK) {
        printf("a2proactive: snapshot failed\n");
        return 1;
    }
    printf("a2proactive: %u bytes path=%s crc=%08lx dirty0=%02x\n",
           (unsigned)sizeof(buf), via_hw ? "hw" : "sw",
           (unsigned long)crc, (unsigned)dirty[0]);
    return 0;
}
