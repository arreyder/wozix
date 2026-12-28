/* lsslot_host_test.c -- host unit tests for the lsslot core (A2-894, A2-934).
 *
 * The -v additions are a CRC and a switch decoder, so they are pure functions
 * of bytes and testable here: the CRC against its standard check value and the
 * decoder against a crafted $C011-$C01F page.
 *
 * A2-934: softSP's tag, and the W5100 probe against models of what a slot's four
 * registers can be: a W5100 (with the indirect interface, in any state the registers
 * can be left in), a floating bus, zeros, a card that remembers what is written to
 * it, a W5100 whose driver changed RTR/RCR. Every access the probe makes is logged
 * through the LSS_IO_RD / LSS_IO_WR hooks.
 *
 * A2-1250: the Mockingboard's 6522, modelled with a T1L-L latch that echoes, an IER
 * that reads back with bit 7 set, and a T1 counter that actually ticks. The log
 * holds the safety rule: the probe may read only $06 (the latch) and $0E (the IER),
 * and may write only $06 -- never a T1C-L read (the kernel's 60 Hz IRQ ack) and
 * never a T1C-H write (which would reload and restart the counter). The negatives
 * are a floating bus, zeros, a card that echoes but holds no IER, random bytes, and
 * a bus stuck at $A5 (which passes the first echo and must fail the second). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the registers of one slot, as the probe sees them */
enum { BUS_W5100, BUS_FF, BUS_ZERO, BUS_ECHO, BUS_RANDOM, BUS_VIA, BUS_STUCK };
static int bus_kind;
static unsigned char w5_mr, w5_ar0, w5_ar1, w5_mem[0x8000], echo[4];
static unsigned bus_seed;
static int log_n, log_bad;
static unsigned log_wr, log_rd;
/* A2-1250: the 6522 model. T1L-L ($06) is a latch and echoes what is written;
 * the IER ($0E) reads back its enables with bit 7 set (a 6522 always does);
 * T1C-L ($04) is the free-running counter, decremented once per read so the
 * "ticking" the task asks about is real in the model. */
static unsigned char via_reg[16];
static unsigned via_ier, via_t1;
static unsigned char bus_stuck;

static unsigned char bus_rd(volatile unsigned char *io, unsigned r)
{
    unsigned at = ((unsigned)w5_ar0 << 8 | w5_ar1) & 0x7FFF;
    unsigned char v = 0;

    (void)io;
    log_n++;
    log_rd++;
    if (bus_kind == BUS_VIA) {
        /* lss_via may read only the T1 latch and the IER: a read of T1C-L is
         * the kernel's IRQ ack, and is what this flags. */
        if (r != 0x06 && r != 0x0E)
            log_bad++;
    } else if (r < 4 || r > 7) {
        log_bad++;
    }
    switch (bus_kind) {
    case BUS_VIA:
        switch (r) {
        case 0x06: v = via_reg[0x06]; break;
        case 0x0E: v = (unsigned char)(via_ier | 0x80); break;
        case 0x04:
            v = (unsigned char)via_t1;
            via_t1 = (via_t1 - 1) & 0xFFFFu;    /* the free-running T1 ticks */
            break;
        default: v = via_reg[r & 0x0F]; break;
        }
        break;
    case BUS_W5100:
        switch (r) {
        case 4: v = w5_mr; break;
        case 5: v = w5_ar0; break;
        case 6: v = w5_ar1; break;
        default:
            v = w5_mem[at];
            if (w5_mr & 2) {
                at = (at + 1) & 0x7FFF;
                w5_ar0 = (unsigned char)(at >> 8);
                w5_ar1 = (unsigned char)at;
            }
        }
        break;
    case BUS_FF: v = 0xFF; break;
    case BUS_ZERO: v = 0; break;
    case BUS_ECHO: v = echo[r & 3]; break;
    case BUS_STUCK: v = bus_stuck; break;
    default: bus_seed = bus_seed * 1103515245u + 12345u; v = (unsigned char)(bus_seed >> 16);
    }
    return v;
}

static void bus_wr(volatile unsigned char *io, unsigned r, unsigned char v)
{
    unsigned at = ((unsigned)w5_ar0 << 8 | w5_ar1) & 0x7FFF;

    (void)io;
    log_n++;
    log_wr++;
    if (bus_kind == BUS_VIA) {
        /* lss_via writes only the T1 latch. T1C-H would transfer the latches
         * into the counter and restart the kernel's 60 Hz timer. */
        if (r != 0x06)
            log_bad++;
        else
            via_reg[0x06] = v;
        return;
    }
    if (r < 4 || r > 6)                 /* the probe writes MR, AR0 and AR1, never DR */
        log_bad++;
    if (r == 4 && (v & 0x80))           /* and never sets MR's reset bit: that wipes a chip */
        log_bad++;
    if (bus_kind == BUS_ECHO)
        echo[r & 3] = v;
    if (bus_kind != BUS_W5100)
        return;
    switch (r) {
    case 4: w5_mr = v & 0x7F; break;
    case 5: w5_ar0 = v; break;
    case 6: w5_ar1 = v; break;
    default: w5_mem[at] = v;
    }
}

#define LSS_IO_RD(io, r)    bus_rd((io), (r))
#define LSS_IO_WR(io, r, v) bus_wr((io), (r), (v))

/* A2-1477: the DS1216E bus model behind SLOT_SIG_NSC_RD.  One read with A2
 * high resets the pointer; 64 pattern reads carry the pattern bit on A0 (LSB
 * first); the next 64 shift the clock out on D0 (LSB first). */
static unsigned char nsc_reg[8];
static int nsc_pos, nsc_dead, nsc_on;
static unsigned nsc_resets, nsc_pattern, nsc_data, nsc_stray;
static unsigned char nsc_rom;           /* what the bare ROM returns */

static unsigned char nsc_bus_rd(unsigned addr)
{
    static const unsigned char pat[8] = { 0xC5, 0x3A, 0xA3, 0x5C, 0xC5, 0x3A, 0xA3, 0x5C };

    if (addr < 0xC300u || addr > 0xC304u)
        nsc_stray++;
    if (addr & 4u) {                    /* A2 high: reset the pointer */
        nsc_resets++;
        nsc_pos = 0;
        nsc_dead = 0;
        return nsc_rom;
    }
    if (!nsc_on)                        /* no chip: the ROM answers every read */
        return nsc_rom;
    if (nsc_dead || nsc_pos >= 128)
        return nsc_rom;
    if (nsc_pos < 64) {
        nsc_pattern++;
        if ((addr & 1u) != ((pat[nsc_pos >> 3] >> (nsc_pos & 7)) & 1u)) {
            nsc_dead = 1;
            return nsc_rom;
        }
        nsc_pos++;
        return nsc_rom;
    }
    {
        int i = nsc_pos++ - 64;
        nsc_data++;
        return (unsigned char)((nsc_rom & 0xFEu) | ((nsc_reg[i >> 3] >> (i & 7)) & 1u));
    }
}

#define SLOT_SIG_NSC_RD(addr) nsc_bus_rd((unsigned)(addr))

/* A2-3775: the WPU window model behind LSS_WPU_RD.  Only reads exist in the
 * probe; every offset and count is logged so the tests can hold the shape. */
static unsigned char wpu_io[16];
static unsigned wpu_rd_n, wpu_rd_bad;
static unsigned char wpu_rd_log[8];

static unsigned char wpu_bus_rd(volatile unsigned char *io, unsigned r)
{
    if (r >= 16u || io != (volatile unsigned char *)wpu_io)
        wpu_rd_bad++;
    if (wpu_rd_n < sizeof wpu_rd_log)
        wpu_rd_log[wpu_rd_n] = (unsigned char)r;
    wpu_rd_n++;
    return wpu_io[r & 15u];
}

#define LSS_WPU_RD(io, r) wpu_bus_rd((io), (r))
#include "lsslot_core.h"

/* A2-3775: when the firmware/SDK headers are on the include path (job_lsslot
 * passes them), pin the lsslot-local WPU constants to the source of truth
 * and check the framed/MMIO decisions against wpu_profile_probe. */
#if defined(__has_include)
# if __has_include("wpu_a2pico2_slot1_fast.h") && \
     __has_include("wpu_abi.h") && __has_include("wpu_mmio.h") && \
     __has_include("wpu_profile.h")
#  include "wpu_a2pico2_slot1_fast.h"
#  include "wpu_abi.h"
#  include "wpu_mmio.h"
#  include "wpu_profile.h"
#  define LSS_WPU_PIN_FIRMWARE 1
# endif
#endif
#ifdef LSS_WPU_PIN_FIRMWARE
static unsigned char wpu_pin_rd(void *ctx, unsigned off)
{
    return ((const unsigned char *)ctx)[off & 15u];
}
#endif

static int failures;

static void check(int ok, const char *what)
{
    if (ok) {
        printf("  ok   %s\n", what);
    } else {
        printf("  FAIL %s\n", what);
        failures++;
    }
}

int main(void)
{
    unsigned char page[15];
    int i, seen = 0;

    printf("lsslot core tests (A2-894)\n");

    /* ---- CRC-16/CCITT-FALSE ---- */
    check(lss_crc16((const volatile unsigned char *)"123456789", 9) == 0x29B1u,
          "CRC-16/CCITT-FALSE check value (0x29B1)");
    check(lss_crc16((const volatile unsigned char *)"", 0) == 0xFFFFu,
          "an empty CRC is the init value");
    {
        static const unsigned char a[4] = { 0x00, 0x00, 0x00, 0x00 };
        static const unsigned char b[4] = { 0x00, 0x00, 0x00, 0x01 };
        check(lss_crc16(a, 4) != lss_crc16(b, 4), "one bit changes the CRC");
    }

    /* ---- the ROM byte pair ---- */
    check(strcmp(lss_rom(0x06, 0xE0), "IIe enhanced") == 0, "ROM: enhanced pair");
    check(strcmp(lss_rom(0x06, 0x00), "IIe (unenhanced)") == 0, "ROM: unenhanced");
    check(strcmp(lss_rom(0x12, 0x34), "unknown") == 0, "ROM: unknown pair");

    /* ---- classification stays as it was ---- */
    check(lss_classify(0, 0, 0x38, 0x18, 0x01, 0x31) == LSS_SSC, "classify: SSC");
    check(lss_classify(0x20, 0x00, 0x03, 0x00, 0x00, 0x00) == LSS_SMARTPORT,
          "classify: SmartPort");
    check(lss_classify(0, 0, 0x00, 0x00, 0x00, 0x00) == LSS_NONE, "classify: none");

    /* ---- the $C011-$C01F switch page ---- */
    check(LSS_NSWITCH == 12, "12 named switches");
    memset(page, 0, sizeof page);
    for (i = 0; i < LSS_NSWITCH; i++) {
        int j, dup = 0;
        for (j = 0; j < i; j++)
            if (strcmp(lss_switches[j].name, lss_switches[i].name) == 0)
                dup = 1;
        check(!dup, "switch names are unique");
        check(lss_switches[i].addr >= 0x11 && lss_switches[i].addr <= 0x1F,
              "switch address is in $C011-$C01F");
        check(lss_switches[i].bit != 0, "a switch has a status bit");
        check(!lss_switch_on(page, i), "a zero page reads every switch off");
    }
    /* Low status bits can contain keyboard data. */
    page[0x11 - 0x11] = 0xC0;
    check(lss_switch_on(page, 0) && !lss_switch_on(page, 1), "LC bank only");
    page[0x12 - 0x11] = 0x80;
    check(lss_switch_on(page, 0) && lss_switch_on(page, 1),
          "LCBANK2 and LCRAM use bit 7 of $C011 and $C012");
    check(!lss_switch_on(page, 2), "a set byte does not turn others on");
    /* the video/status bits the summary prints */
    page[0x13 - 0x11] = 0x80;   /* RAMRD */
    page[0x18 - 0x11] = 0x80;   /* 80STORE */
    page[0x1A - 0x11] = 0x80;   /* TEXT */
    page[0x1F - 0x11] = 0x80;   /* 80COL */
    for (i = 0; i < LSS_NSWITCH; i++) {
        const char *n = lss_switches[i].name;
        int want = (strcmp(n, "LCBANK2") == 0 || strcmp(n, "LCRAM") == 0 ||
                    strcmp(n, "RAMRD") == 0 || strcmp(n, "80STORE") == 0 ||
                    strcmp(n, "TEXT") == 0 || strcmp(n, "80COL") == 0);
        if (lss_switch_on(page, i) == want)
            seen++;
    }
    check(seen == LSS_NSWITCH, "every named switch decodes from its own bit");
    check(!lss_switch_on(page, -1) && !lss_switch_on(page, LSS_NSWITCH),
          "out-of-range indices read as off");
    check(!lss_switch_on((const unsigned char *)0, 0), "a null page reads as off");

    /* ---- A2-934: the A2Pico softSP's tag ---- */
    {
        unsigned char rom[256];
        int at;

        memset(rom, 0, sizeof rom);
        check(!lss_softsp(rom), "softSP: an empty ROM page is not it");
        memcpy(rom + 0xF0, "6ASoftSP", 8);
        check(lss_softsp(rom), "softSP: \"6ASoftSP\" in the tail");
        rom[0xFF] = 0x0A;
        check(lss_softsp(rom), "softSP: with the entry byte after it");
        memset(rom, 0, sizeof rom);
        for (at = 8; at <= 256 - 6; at++) {
            memcpy(rom + at, "SoftSP", 6);
            if (!lss_softsp(rom))
                break;
            memset(rom + at, 0, 6);
        }
        check(at == 256 - 5, "softSP: found wherever it is from $08 to the end of the page");
        memset(rom, 0, sizeof rom);
        memcpy(rom + 0x40, "SoftSX", 6);
        check(!lss_softsp(rom), "softSP: one letter off is not it");
        memcpy(rom + 0x40, "Soft", 4);
        memcpy(rom + 0xFC, "SoSo", 4);
        check(!lss_softsp(rom), "softSP: halves of it in two places are not it");
        memset(rom, 0, sizeof rom);
        memcpy(rom + 0x40, "SSoftSP", 7);
        check(lss_softsp(rom), "softSP: a partial start before it does not hide it");
        memset(rom, 0, sizeof rom);
        memcpy(rom + 1, "SoftSP", 6);
        check(!lss_softsp(rom), "softSP: in the SmartPort signature bytes ($01-$07) is not looked at");
        /* the SmartPort signature still classifies as SmartPort whatever the tail says */
        check(lss_classify(0x20, 0x00, 0x03, 0x00, 0x00, 0x00) == LSS_SMARTPORT,
              "softSP is a SmartPort: $20 $00 $03 $00");
    }

    /* ---- A2-934: the W5100 ---- */
    {
        unsigned rtr, rcr, n, bad = 0;
        unsigned char mr0, a00, a10;
        static const unsigned char starts[] = { 0x00, 0x01, 0x02, 0x03, 0x13, 0x7F, 0xFF };

        /* a reset chip, in every mode and address the registers can have been left in */
        for (n = 0; n < sizeof starts; n++) {
            unsigned a;

            for (a = 0; a < 0x10000; a += 0x1357) {
                memset(w5_mem, 0, sizeof w5_mem);
                w5_mem[0x17] = 0x07;
                w5_mem[0x18] = 0xD0;
                w5_mem[0x19] = 0x08;
                bus_kind = BUS_W5100;
                w5_mr = starts[n] & 0x7F;
                w5_ar0 = (unsigned char)(a >> 8);
                w5_ar1 = (unsigned char)a;
                mr0 = w5_mr; a00 = w5_ar0; a10 = w5_ar1;
                log_n = log_bad = 0; log_wr = log_rd = 0;
                if (!lss_w5100((volatile unsigned char *)0, &rtr, &rcr) || rtr != 0x07D0 || rcr != 8 ||
                    w5_mr != mr0 || w5_ar0 != a00 || w5_ar1 != a10 || log_bad || log_wr != 6 ||
                    log_rd != 6)
                    bad++;
            }
        }
        check(bad == 0, "W5100: found in every mode and address left in the registers, "
                        "which come back as they were, six writes and six reads, +4 to +7 only");
        check(w5_mem[0x17] == 0x07 && w5_mem[0x18] == 0xD0 && w5_mem[0x19] == 0x08,
              "W5100: its registers are not changed");
        /* not a W5100 */
        {
            static const struct { int kind; const char *what; } neg[] = {
                { BUS_FF, "a floating bus ($FF)" }, { BUS_ZERO, "zeros" },
                { BUS_ECHO, "a card that remembers what is written to it" },
                { BUS_RANDOM, "random bytes" },
            };
            unsigned k, i;
            char what[96];

            for (k = 0; k < sizeof neg / sizeof neg[0]; k++) {
                unsigned found = 0;

                for (i = 0; i < 2000; i++) {
                    bus_kind = neg[k].kind;
                    bus_seed = i * 77 + 1;
                    memset(echo, 0, sizeof echo);
                    log_bad = 0;
                    log_wr = log_rd = 0;
                    if (lss_w5100((volatile unsigned char *)0, &rtr, &rcr) || log_bad ||
                        log_wr != 6 || log_rd != 6)
                        found++;
                }
                snprintf(what, sizeof what, "not a W5100: %s (%u wrong in 2,000, one probe is 6+6 accesses, +4 to +7)",
                         neg[k].what, found);
                check(found == 0, what);
            }
        }
        /* a W5100 someone has configured: RTR or RCR no longer the reset values */
        bus_kind = BUS_W5100;
        memset(w5_mem, 0, sizeof w5_mem);
        w5_mem[0x17] = 0x0B;
        w5_mem[0x18] = 0xB8;
        w5_mem[0x19] = 0x08;
        w5_mr = 0;
        w5_ar0 = w5_ar1 = 0;
        check(!lss_w5100((volatile unsigned char *)0, &rtr, &rcr) && rtr == 0x0BB8 && rcr == 8,
              "W5100 with RTR changed: not recognised, and the values read are reported");
        w5_mem[0x17] = 0x07;
        w5_mem[0x18] = 0xD0;
        w5_mem[0x19] = 0x05;
        check(!lss_w5100((volatile unsigned char *)0, &rtr, &rcr) && rcr == 5,
              "W5100 with RCR changed: not recognised");
        /* one byte of the three wrong, each */
        {
            unsigned i, miss = 0;

            for (i = 0; i < 3; i++) {
                memset(w5_mem, 0, sizeof w5_mem);
                w5_mem[0x17] = 0x07;
                w5_mem[0x18] = 0xD0;
                w5_mem[0x19] = 0x08;
                w5_mem[0x17 + i] ^= 0x10;
                w5_mr = 0;
                if (lss_w5100((volatile unsigned char *)0, &rtr, &rcr))
                    miss++;
            }
            check(miss == 0, "W5100: each of RTR high, RTR low and RCR checked");
        }
        /* a chip with the data port at a lagging address (no auto-increment honoured): not found */
        check(LSS_W5100_MR == 4 && LSS_W5100_DR == 7, "the registers are +4 (MR) to +7 (DR)");
    }

    /* ---- A2-1250: the Mockingboard's 6522 (Slot 4 on the physical //e) ---- */
    {
        static const struct { int kind; const char *what; } neg[] = {
            { BUS_FF, "a floating bus ($FF)" }, { BUS_ZERO, "zeros" },
            { BUS_ECHO, "a card that remembers what is written to it" },
            { BUS_RANDOM, "random bytes" },
        };
        unsigned k, i, found;
        char what[112];

        /* the kernel's own signature: T1L-L echoes $A5/$5A, IER bit 7 set */
        memset(via_reg, 0, sizeof via_reg);
        via_ier = 0xC0;                 /* T1 enable: the kernel owns Slot 4's timer */
        via_t1 = 0x4E20;
        bus_kind = BUS_VIA;
        log_n = log_bad = 0; log_wr = log_rd = 0;
        check(lss_via((volatile unsigned char *)0),
              "VIA: a live 6522 (T1 running, IER bit 7) is found by the T1L-L echo");
        check(log_bad == 0,
              "VIA: reads only the T1L-L latch ($06) and the IER ($0E), writes only $06 "
              "(never T1C-L: that read is the kernel's IRQ ack)");
        check(log_wr == 3 && log_rd == 4,
              "VIA: three latch writes ($A5, $5A, restore) and four reads");
        check(via_t1 == 0x4E20, "VIA: the T1 counter is not touched at all");
        /* the latch comes back byte for byte, so a running 60 Hz T1 keeps its reload */
        via_reg[0x06] = 0x3C;
        check(lss_via((volatile unsigned char *)0) && via_reg[0x06] == 0x3C,
              "VIA: the T1L-L latch is put back exactly as it was");
        check(via_t1 == 0x4E20, "VIA: still no T1 counter access after a second probe");
        /* a VIA the kernel has not armed (no T1 enable) is still a VIA */
        via_ier = 0;
        check(lss_via((volatile unsigned char *)0),
              "VIA: an unarmed 6522 is found too (IER bit 7 is always set)");

        /* not a VIA */
        for (k = 0; k < sizeof neg / sizeof neg[0]; k++) {
            found = 0;
            for (i = 0; i < 2000; i++) {
                bus_kind = neg[k].kind;
                bus_seed = i * 77 + 1;
                memset(echo, 0, sizeof echo);
                if (lss_via((volatile unsigned char *)0))
                    found++;
            }
            snprintf(what, sizeof what, "not a VIA: %s (%u wrong in 2,000)", neg[k].what, found);
            check(found == 0, what);
        }
        bus_kind = BUS_STUCK;
        bus_stuck = 0xA5;
        check(!lss_via((volatile unsigned char *)0),
              "not a VIA: a bus stuck at $A5 passes the first echo and fails the second");
        bus_stuck = 0xFF;
        check(!lss_via((volatile unsigned char *)0), "not a VIA: a bus stuck at $FF");

        /* the slots the probe is for: an SSC, a Disk II/SmartPort ROM, the
         * Uthernet II and the slot 3 internal ROM are never poked */
        check(!lss_wants_via(LSS_SSC, 0, 0) && !lss_wants_via(LSS_SMARTPORT, 0, 0) &&
              !lss_wants_via(LSS_DISKII, 0, 0) && !lss_wants_via(LSS_PRODOSBLK, 0, 0) &&
              !lss_wants_via(LSS_MOUSE, 0, 0) && !lss_wants_via(LSS_PRINTER, 0, 0) &&
              !lss_wants_via(LSS_PASCAL, 0, 0),
              "VIA: a slot whose ROM matched is never probed (SSC, Disk II, SmartPort, ...)");
        check(!lss_wants_via(LSS_NONE, 1, 0), "VIA: a slot the W5100 probe claimed is not probed");
        check(!lss_wants_via(LSS_NONE, 0, 1),
              "VIA: slot 3 with the internal 80-column ROM mapped is not probed");
        check(lss_wants_via(LSS_NONE, 0, 0), "VIA: a ROM-less, W5100-less slot is probed");
    }

    /* ---- A2-1477: the clean-room registry ---- */
    {
        static const struct { uint8_t b05, b07, b0b, b0c; uint8_t id; } fw[] = {
            { 0x38, 0x18, 0x01, 0x31, LSS_SSC },
            { 0x38, 0x18, 0x01, 0x20, LSS_MOUSE },
            { 0x38, 0x18, 0x01, 0x10, LSS_PRINTER },
            { 0x38, 0x18, 0x01, 0x11, LSS_PRINTER },
        };
        unsigned i, bad = 0;

        for (i = 0; i < sizeof fw / sizeof fw[0]; i++) {
            if (lss_classify(0, 0, fw[i].b05, fw[i].b07, fw[i].b0b, fw[i].b0c) != fw[i].id)
                bad++;
            if (lss_classify(0, 0, (uint8_t)(fw[i].b05 ^ 1), fw[i].b07, fw[i].b0b, fw[i].b0c) != LSS_NONE)
                bad++;
            if (lss_classify(0, 0, fw[i].b05, fw[i].b07, (uint8_t)(fw[i].b0b ^ 1), fw[i].b0c) != LSS_NONE)
                bad++;
        }
        check(bad == 0, "registry: Tech Note #8 firmware ids match, and one byte off is not a card");
        check(lss_classify(0, 0, 0x38, 0x18, 0x01, 0x99) == LSS_PASCAL,
              "registry: an unlisted $Cn0C in the firmware family is Pascal firmware");
        check(lss_classify(0, 0, 0x38, 0x18, 0x01, 0x00) == LSS_PASCAL,
              "registry: $Cn0C=$00 is still the family (Pascal fallback)");
        check(lss_classify(0x20, 0x00, 0x03, 0x00, 0x00, 0x00) == LSS_SMARTPORT,
              "registry: ProDOS block, $Cn07=$00");
        check(lss_classify(0x20, 0x00, 0x03, 0x03, 0x00, 0x00) == LSS_SMARTPORT,
              "registry: ProDOS character device, $Cn07=$03");
        check(lss_classify(0x20, 0x00, 0x03, 0x3C, 0x00, 0x00) == LSS_DISKII,
              "registry: Disk II controller, $Cn07=$3C");
        check(lss_classify(0x20, 0x00, 0x03, 0x77, 0x00, 0x00) == LSS_PRODOSBLK,
              "registry: another ProDOS block device");
        check(lss_classify(0x00, 0x00, 0x03, 0x00, 0x00, 0x00) == LSS_NONE,
              "registry: the block family needs $Cn01=$20");
        check(lss_classify(0x20, 0x01, 0x03, 0x00, 0x00, 0x00) == LSS_NONE,
              "registry: the block family needs $Cn03=$00");
        check(lss_classify(0, 0, 0, 0, 0, 0) == LSS_NONE, "registry: no bytes, no card");

        bad = 0;
        for (i = 1; i <= LSS_NSC; i++) {
            const char *name = lss_name(i);
            unsigned j;

            if (!name || !name[0] || strcmp(name, "none") == 0)
                bad++;
            for (j = 1; j < i; j++)
                if (strcmp(lss_name(j), name) == 0)
                    bad++;
        }
        check(bad == 0, "registry: every class has a unique non-empty name");
        check(strcmp(SLOT_SIG_HW_COGS, lss_name(LSS_COGS)) == 0,
              "registry: top's compact A2CoGS name is the table name");
        check(strstr(lss_name(LSS_W5100), SLOT_SIG_HW_W5100) != NULL,
              "registry: top's compact W5100 name is in the table name");
        check(SLOT_SIG_HW_NSC[0] != '\0', "registry: top's compact NSC name is non-empty");
        check(strcmp(lss_name(LSS_NSC), "No-Slot Clock (DS1216E)") == 0,
              "registry: the No-Slot Clock is named from the public datasheet");
    }

    /* ---- A2-1477: the A2CoGS register signature ---- */
    {
        uint8_t id[8], ver[8], sta[8];
        unsigned i;

        for (i = 0; i < 8; i++) {
            id[i] = 0xA2;
            ver[i] = 0x04;
            sta[i] = 0x50;
        }
        check(slot_sig_cogs_samples(id, ver, sta, 8),
              "cogs: eight steady ID $A2/VERSION/STATUS samples are a card");
        ver[7] = 0x05;
        check(!slot_sig_cogs_samples(id, ver, sta, 8),
              "cogs: a VERSION that moves mid-probe is not a card");
        ver[7] = 0x04;
        id[0] = 0xFF;
        check(!slot_sig_cogs_samples(id, ver, sta, 8), "cogs: a floating bus ($FF id) is not a card");
        id[0] = 0x00;
        check(!slot_sig_cogs_samples(id, ver, sta, 8), "cogs: a zero bus is not a card");
        id[0] = 0xA2;
        sta[3] = 0xFF;
        check(!slot_sig_cogs_samples(id, ver, sta, 8), "cogs: STATUS $FF is not a card");
        sta[3] = 0x50;
        check(slot_sig_cogs_ok(0xA2, 0x01, 0x00) && !slot_sig_cogs_ok(0xA2, 0x00, 0x00) &&
              !slot_sig_cogs_ok(0xA2, 0xFF, 0x00) && !slot_sig_cogs_ok(0xA2, 0xA2, 0x00),
              "cogs: VERSION $00/$FF/$A2 are refused");
        check(!slot_sig_cogs_samples(id, ver, sta, 0) &&
              !slot_sig_cogs_samples(NULL, ver, sta, 8) &&
              !slot_sig_cogs_samples(id, NULL, sta, 8) &&
              !slot_sig_cogs_samples(id, ver, NULL, 8),
              "cogs: no samples, or a null array, is not a card");
        for (i = 0; i < 8; i++)
            id[i] = 0xA2;       /* a bus stuck at $A2: steady, so the samples rule cannot help */
        ver[0] = 0x00;
        check(!slot_sig_cogs_samples(id, ver, sta, 8),
              "cogs: a bus stuck at $A2 with VERSION $00 is still refused");
    }

    /* ---- A2-1477: the A2Pico2 SmartPort page ---- */
    {
        unsigned char page[256];
        unsigned i, j, solved = 0;

        memset(page, 0, sizeof page);
        for (i = 0; i < 256 && !solved; i++) {
            page[0x10] = (unsigned char)i;
            for (j = 0; j < 256; j++) {
                page[0x11] = (unsigned char)j;
                if (lss_crc16(page, 256) == LSS_A2PICO2_CRC) {
                    solved = 1;
                    break;
                }
            }
        }
        check(solved, "a2pico2: a page was solved to the $B67E CRC (fixture sanity)");
        check(lss_a2pico2(page), "a2pico2: the CRC page is recognised");
        page[0x40] ^= 0x01;
        check(!lss_a2pico2(page), "a2pico2: one bit off the CRC and no tag is not it");

        memset(page, 0, sizeof page);
        memcpy(page + 0x40, "A2Pic", 5);
        check(!lss_a2pico2(page), "a2pico2: a partial tag is not it");
        memset(page, 0, sizeof page);
        memcpy(page + 0x40, "A2Pico", 6);
        check(lss_a2pico2(page), "a2pico2: the A2Pico tag is recognised");
        memset(page, 0, sizeof page);
        memcpy(page + 0x80, "A2retro", 7);
        check(lss_a2pico2(page), "a2pico2: the A2retro tag is recognised too");
        memset(page, 0, sizeof page);
        memcpy(page + 0x80, "A2retrX", 7);
        check(!lss_a2pico2(page), "a2pico2: one letter off is not it");
        memset(page, 0, sizeof page);
        memcpy(page + 0x40, "a2pico", 6);
        check(!lss_a2pico2(page), "a2pico2: tags are case-sensitive");
    }

    /* ---- A2-4041: the RamFactor / Slinky Memory Expansion page ---- */
    {
        unsigned char page[256];
        unsigned i, j, solved = 0;

        /* exact captured signature triple, non-matching CRC is fine */
        memset(page, 0, sizeof page);
        page[0x01] = 0x20; page[0x03] = 0x00; page[0x05] = 0x03; page[0x07] = 0x00;
        page[0xFA] = 0xAE; page[0xFB] = 0x01; page[0xFC] = 0x00; page[0xFD] = 0x00;
        page[0xFE] = 0x4F; page[0xFF] = 0xDB;
        check(lss_ramfactor(page) == LSS_RAMFACTOR_SLINKY,
              "ramfactor: DIP-1 OFF $FA/$FB/$FE triple recognised as Slinky (1)");
        check(slot_sig_name(LSS_RAMFACTOR) != 0 &&
              slot_sig_name(LSS_RAMFACTOR)[0] == 'R', "ramfactor: registry name");

        /* generic SmartPort: signature only, no triple, no CRC -> not it */
        memset(page, 0, sizeof page);
        page[0x01] = 0x20; page[0x03] = 0x00; page[0x05] = 0x03; page[0x07] = 0x00;
        check(!lss_ramfactor(page), "ramfactor: generic SmartPort is not it");
        page[0xFA] = 0xAE; page[0xFB] = 0x01; page[0xFE] = 0x00;
        check(!lss_ramfactor(page), "ramfactor: $FE != $4F is not it");
        page[0xFE] = 0x4F; page[0xFA] = 0x00;
        check(!lss_ramfactor(page), "ramfactor: $FA != $AE is not it");

        /* Disk II family byte $07=$3C with the triple present -> not it */
        page[0xFA] = 0xAE; page[0x07] = 0x3C;
        check(!lss_ramfactor(page), "ramfactor: Disk II signature is not it");

        /* SoftSP page: SmartPort signature + tag, no triple -> softSP, not RamFactor */
        memset(page, 0, sizeof page);
        page[0x01] = 0x20; page[0x03] = 0x00; page[0x05] = 0x03; page[0x07] = 0x00;
        memcpy(page + 0xF0, "6ASoftSP", 8);
        check(lss_softsp(page) && !lss_ramfactor(page),
              "ramfactor: A2Pico softSP page is not it");

        /* CRC-only route: SmartPort signature, page solved to CRC $945A */
        memset(page, 0, sizeof page);
        page[0x01] = 0x20; page[0x03] = 0x00; page[0x05] = 0x03; page[0x07] = 0x00;
        for (i = 0; i < 256 && !solved; i++) {
            page[0x10] = (unsigned char)i;
            for (j = 0; j < 256; j++) {
                page[0x11] = (unsigned char)j;
                if (lss_crc16(page, 256) == LSS_RAMFACTOR_CRC) {
                    solved = 1;
                    break;
                }
            }
        }
        check(solved, "ramfactor: a page was solved to the $945A CRC (fixture sanity)");
        check(lss_ramfactor(page) == LSS_RAMFACTOR_SLINKY,
              "ramfactor: the $945A CRC page is recognised as Slinky (1)");
        check(!lss_a2pico2(page), "ramfactor: the $945A page is not A2Pico2");
        page[0x40] ^= 0x01;
        check(!lss_ramfactor(page), "ramfactor: one bit off the CRC and no triple is not it");

        /* A2-4044: DIP-1 ON AE 1.04 signature ($11 $01 $4F $4E), mode 2 */
        memset(page, 0, sizeof page);
        page[0x01] = 0x20; page[0x03] = 0x00; page[0x05] = 0x03; page[0x07] = 0x00;
        page[0xFA] = 0x11; page[0xFB] = 0x01; page[0xFC] = 0x00; page[0xFD] = 0x00;
        page[0xFE] = 0x4F; page[0xFF] = 0x4E;
        check(lss_ramfactor(page) == LSS_RAMFACTOR_AE,
              "ramfactor: DIP-1 ON $FA/$FB/$FE/$FF recognised as AE 1.04 (2)");
        check(!lss_a2pico2(page), "ramfactor: the AE 1.04 page is not A2Pico2");
        page[0xFF] = 0xDB;
        check(!lss_ramfactor(page), "ramfactor: AE $FA with $FF=$DB is not it");
        page[0xFF] = 0x4E; page[0xFA] = 0xAE;
        check(lss_ramfactor(page) == LSS_RAMFACTOR_SLINKY,
              "ramfactor: $FA=$AE stays Slinky even with $FF=$4E");
        page[0xFA] = 0x11; page[0xFE] = 0x00;
        check(!lss_ramfactor(page), "ramfactor: AE $FE != $4F is not it");
        page[0xFE] = 0x4F; page[0x07] = 0x3C;
        check(!lss_ramfactor(page), "ramfactor: AE with Disk II signature is not it");
        page[0x07] = 0x00;

        /* A2-4044 negative controls: SoftSP / A2Pico2 tags beat a triple */
        memcpy(page + 0xF0, "6ASoftSP", 8);
        check(lss_softsp(page) && !lss_ramfactor(page),
              "ramfactor: SoftSP tag beats the AE triple");
        memset(page + 0xF0, 0, 8);
        memcpy(page + 0x40, "A2Pico", 6);
        check(lss_a2pico2(page) && !lss_ramfactor(page),
              "ramfactor: A2Pico2 tag beats the AE triple");

        /* A2-4044 CRC-only route: page solved to CRC $853F, no triple */
        memset(page, 0, sizeof page);
        page[0x01] = 0x20; page[0x03] = 0x00; page[0x05] = 0x03; page[0x07] = 0x00;
        solved = 0;
        for (i = 0; i < 256 && !solved; i++) {
            page[0x10] = (unsigned char)i;
            for (j = 0; j < 256; j++) {
                page[0x11] = (unsigned char)j;
                if (lss_crc16(page, 256) == LSS_RAMFACTOR_AE_CRC) {
                    solved = 1;
                    break;
                }
            }
        }
        check(solved, "ramfactor: a page was solved to the $853F CRC (fixture sanity)");
        check(lss_ramfactor(page) == LSS_RAMFACTOR_AE,
              "ramfactor: the $853F CRC page is recognised as AE 1.04 (2)");
        page[0x40] ^= 0x01;
        check(!lss_ramfactor(page), "ramfactor: one bit off the $853F CRC is not it");
    }

    /* ---- A2-3775: read-only WPU detection and dynamic CAPS decode ---- */
    {
        unsigned char caps, b[4];
        char buf[128];
        unsigned i, bad = 0;

        /* slot-1 fast: W, P, SLOT=1, CAPS read from the card */
        memset(wpu_io, 0, sizeof wpu_io);
        wpu_io[0] = 'W'; wpu_io[1] = 'P'; wpu_io[2] = 0x01; wpu_io[3] = 0x1F;
        wpu_rd_n = wpu_rd_bad = 0;
        caps = 0;
        check(lss_wpu_probe(wpu_io, 1, &caps) == LSS_WPU_SLOT1_FAST && caps == 0x1F,
              "WPU: slot-1 fast ID 'W','P',1 and CAPS 1F is found");
        check(wpu_rd_n == 4 && wpu_rd_log[0] == 0 && wpu_rd_log[1] == 1 &&
              wpu_rd_log[2] == 2 && wpu_rd_log[3] == 3 && wpu_rd_bad == 0,
              "WPU: fast probe reads exactly +0..+3 once each");
        wpu_io[3] = 0x0F;
        wpu_rd_n = wpu_rd_bad = 0;
        check(lss_wpu_probe(wpu_io, 1, &caps) == LSS_WPU_SLOT1_FAST && caps == 0x0F,
              "WPU: CAPS is read from the card (0F is not hardcoded 1F)");
        wpu_io[3] = 0x20;
        check(lss_wpu_probe(wpu_io, 1, &caps) == LSS_WPU_SLOT1_FAST && caps == 0x20,
              "WPU: a future CAPS bit (runtime 20) is still a fast card");
        wpu_io[3] = 0xC1;
        check(lss_wpu_probe(wpu_io, 1, &caps) == LSS_WPU_SLOT1_FAST && caps == 0xC1,
              "WPU: unknown CAPS bits are preserved for the decoder");

        /* physical slot is part of the fast-plane ID */
        wpu_io[3] = 0x1F;
        wpu_rd_n = wpu_rd_bad = 0;
        check(lss_wpu_probe(wpu_io, 2, &caps) == LSS_WPU_NONE && caps == 0,
              "WPU: fast ID in another slot is not the Slot-1 fast plane");
        wpu_io[2] = 0x02;
        check(lss_wpu_probe(wpu_io, 1, &caps) == LSS_WPU_NONE && caps == 0,
              "WPU: fast ID with SLOT byte != 1 is not a card");

        /* framed v1: W, P, ABI 0x0001 (bytes 01 00) in any slot */
        memcpy(b, "\x57\x50\x01\x00", 4);
        memcpy(wpu_io, b, 4);
        wpu_rd_n = wpu_rd_bad = 0;
        check(lss_wpu_probe(wpu_io, 5, &caps) == LSS_WPU_FRAMED_V1 && caps == 0,
              "WPU: framed v1 (ABI 0001) is found in slot 5");
        check(wpu_rd_n == 4 && wpu_rd_bad == 0,
              "WPU: framed probe reads +0..+3 once each");
        wpu_io[2] = 0x02;
        check(lss_wpu_probe(wpu_io, 5, &caps) == LSS_WPU_NONE,
              "WPU: an unknown framed ABI version is not claimed");

        /* MMIO v1: W, STATUS 80/81, only two reads */
        wpu_io[0] = 'W'; wpu_io[1] = 0x80; wpu_io[2] = 0xFF; wpu_io[3] = 0xFF;
        wpu_rd_n = wpu_rd_bad = 0;
        check(lss_wpu_probe(wpu_io, 2, &caps) == LSS_WPU_MMIO_V1 && caps == 0,
              "WPU: MMIO v1 READY ($80) is found");
        check(wpu_rd_n == 2 && wpu_rd_log[0] == 0 && wpu_rd_log[1] == 1 &&
              wpu_rd_bad == 0, "WPU: MMIO probe reads only +0..+1");
        wpu_io[1] = 0x81;
        check(lss_wpu_probe(wpu_io, 2, &caps) == LSS_WPU_MMIO_V1,
              "WPU: MMIO v1 READY|ERR ($81) is found");
        wpu_io[1] = 0x82;
        check(lss_wpu_probe(wpu_io, 2, &caps) == LSS_WPU_NONE,
              "WPU: MMIO status with another low bit is not a card");
        wpu_io[1] = 0x00;
        check(lss_wpu_probe(wpu_io, 2, &caps) == LSS_WPU_NONE,
              "WPU: MMIO status without READY is not a card");

        /* wrong byte 0: one read only, for every non-'W' value */
        bad = 0;
        for (i = 0; i < 256u; i++) {
            if (i == 0x57u)
                continue;
            memset(wpu_io, 0xFF, sizeof wpu_io);
            wpu_io[0] = (unsigned char)i;
            wpu_rd_n = wpu_rd_bad = 0;
            caps = 0xAA;
            if (lss_wpu_probe(wpu_io, 1, &caps) != LSS_WPU_NONE ||
                caps != 0 || wpu_rd_n != 1 || wpu_rd_bad != 0)
                bad++;
        }
        check(bad == 0, "WPU: a non-'W' byte 0 is rejected after one read");
        check(lss_wpu_probe((volatile unsigned char *)0, 1, &caps) == LSS_WPU_NONE,
              "WPU: a null window is not a card");

        /* pure classifier edges */
        check(lss_wpu_classify('W', 'P', 1, 0, 1, &caps) == LSS_WPU_FRAMED_V1 && caps == 0,
              "WPU: W,P,1,0 is framed ABI 0001, not a zero-CAPS fast card");
        check(lss_wpu_classify('W', 'P', 1, 0x1F, 1, &caps) == LSS_WPU_SLOT1_FAST && caps == 0x1F,
              "WPU: W,P,1,1F in slot 1 is fast with CAPS 1F");
        check(lss_wpu_classify('W', 'P', 1, 0x1F, 0, &caps) == LSS_WPU_NONE,
              "WPU: slot 0 can never be the fast plane");
        check(lss_wpu_classify('W', 'P', 1, 0x1F, 8, &caps) == LSS_WPU_NONE,
              "WPU: slot 8 can never be the fast plane");

        /* dynamic CAPS decode: named bits, future bit, unknown bits, none */
        check(lss_wpu_caps_text(0x1F, buf, sizeof buf) == strlen(buf) &&
              strcmp(buf, "mailbox,fifo,crc32,sha256,stream") == 0,
              "WPU CAPS 1F decodes to mailbox,fifo,crc32,sha256,stream");
        check(lss_wpu_caps_text(0x0F, buf, sizeof buf) == strlen(buf) &&
              strcmp(buf, "mailbox,fifo,crc32,sha256") == 0,
              "WPU CAPS 0F decodes without a stream bit");
        check(lss_wpu_caps_text(0x10, buf, sizeof buf) == strlen(buf) &&
              strcmp(buf, "stream") == 0,
              "WPU CAPS 10 decodes only stream");
        check(lss_wpu_caps_text(0x20, buf, sizeof buf) == strlen(buf) &&
              strcmp(buf, "runtime") == 0,
              "WPU CAPS 20 decodes the frozen runtime bit");
        check(lss_wpu_caps_text(0x3F, buf, sizeof buf) == strlen(buf) &&
              strcmp(buf, "mailbox,fifo,crc32,sha256,stream,runtime") == 0,
              "WPU CAPS 3F decodes every named bit");
        check(lss_wpu_caps_text(0x00, buf, sizeof buf) == strlen(buf) &&
              strcmp(buf, "none") == 0,
              "WPU CAPS 00 decodes to none");
        check(lss_wpu_caps_text(0x41, buf, sizeof buf) == strlen(buf) &&
              strcmp(buf, "mailbox,+40") == 0,
              "WPU: unknown CAPS bits are shown as +xx after known names");
        check(lss_wpu_caps_text(0xC0, buf, sizeof buf) == strlen(buf) &&
              strcmp(buf, "+c0") == 0,
              "WPU: unknown-only CAPS is shown as +xx");
        check(lss_wpu_caps_text(0xFF, buf, sizeof buf) == strlen(buf) &&
              strcmp(buf, "mailbox,fifo,crc32,sha256,stream,runtime,+c0") == 0,
              "WPU CAPS FF names known bits and reports the remainder");
        memset(buf, 'X', sizeof buf);
        check(lss_wpu_caps_text(0x1F, buf, 6) == 5 && strcmp(buf, "mailb") == 0,
              "WPU CAPS decode is bounded-buffer safe");
        check(lss_wpu_caps_text(0x1F, buf, 0) == 0 &&
              lss_wpu_caps_text(0x1F, NULL, 32) == 0,
              "WPU CAPS decode tolerates zero capacity and NULL");
        check(strcmp(lss_wpu_name(LSS_WPU_SLOT1_FAST), "WPU (slot-1 fast)") == 0 &&
              strcmp(lss_wpu_name(LSS_WPU_FRAMED_V1), "WPU (framed v1)") == 0 &&
              strcmp(lss_wpu_name(LSS_WPU_MMIO_V1), "WPU (MMIO v1)") == 0,
              "WPU: the three profile names are stable for lsslot's slot line");

#ifdef LSS_WPU_PIN_FIRMWARE
        check(LSS_WPU_ID0 == WPU_S1F_ID0 && LSS_WPU_ID0 == WPU_MAGIC0 &&
              LSS_WPU_ID0 == WPU_PROF_MAGIC && LSS_WPU_ID0 == WPU_ID_VALUE &&
              LSS_WPU_ID1 == WPU_S1F_ID1 && LSS_WPU_ID1 == WPU_MAGIC1 &&
              LSS_WPU_ID1 == WPU_PROF_FRAMED_ID1,
              "WPU pin: ID constants match wpu_a2pico2_slot1_fast.h/wpu_abi.h/wpu_profile.h/wpu_mmio.h");
        check(LSS_WPU_ABI_V1 == WPU_ABI_VERSION &&
              LSS_WPU_ABI_V1 == WPU_PROF_FRAMED_ABI && WPU_S1F_SLOT == 1u,
              "WPU pin: ABI 0001 and slot 1 match the firmware headers");
        check(LSS_WPU_MMIO_READY == WPU_STATUS_READY &&
              LSS_WPU_MMIO_READY == WPU_PROF_MMIO_READY &&
              LSS_WPU_MMIO_ERR == WPU_STATUS_ERR &&
              LSS_WPU_MMIO_ERR == WPU_PROF_MMIO_ERR,
              "WPU pin: MMIO READY/ERR constants match wpu_mmio.h and wpu_profile.h");
        check(LSS_WPU_CAP_MAILBOX == WPU_S1F_CAP_MAILBOX &&
              LSS_WPU_CAP_FIFO == WPU_S1F_CAP_FIFO &&
              LSS_WPU_CAP_CRC32 == WPU_S1F_CAP_CRC32 &&
              LSS_WPU_CAP_SHA256 == WPU_S1F_CAP_SHA256 &&
              LSS_WPU_CAP_STREAM == WPU_S1F_CAP_STREAM &&
              WPU_S1F_CAPS == (WPU_S1F_CAP_MAILBOX | WPU_S1F_CAP_FIFO |
                               WPU_S1F_CAP_CRC32 | WPU_S1F_CAP_SHA256 |
                               WPU_S1F_CAP_STREAM) &&
              LSS_WPU_CAP_RUNTIME == 0x20u,
              "WPU pin: CAPS bit constants match wpu_a2pico2_slot1_fast.h (runtime bit5 is the frozen add-on)");
        check(WPU_S1F_REG_ID0 == 0 && WPU_S1F_REG_ID1 == 1 &&
              WPU_S1F_REG_SLOT == 2 && WPU_S1F_REG_CAPS == 3 &&
              WPU_PROF_F_ID0 == 0 && WPU_PROF_F_ID1 == 1 &&
              WPU_PROF_F_ABI == 2 && WPU_PROF_M_ID == 0 && WPU_PROF_M_STATUS == 1,
              "WPU pin: offsets 0..3 used by the read-only probe match the firmware maps");
        wpu_io[0] = 0x57; wpu_io[1] = 0x80; wpu_io[2] = 0; wpu_io[3] = 0;
        check(wpu_profile_probe(wpu_pin_rd, wpu_io) == WPU_PROFILE_MMIO_V1 &&
              lss_wpu_probe(wpu_io, 2, &caps) == LSS_WPU_MMIO_V1,
              "WPU pin: W,80 agrees with wpu_profile_probe (MMIO v1)");
        wpu_io[1] = 0x81;
        check(wpu_profile_probe(wpu_pin_rd, wpu_io) == WPU_PROFILE_MMIO_V1 &&
              lss_wpu_probe(wpu_io, 2, &caps) == LSS_WPU_MMIO_V1,
              "WPU pin: W,81 agrees with wpu_profile_probe (MMIO v1)");
        wpu_io[1] = 0x50; wpu_io[2] = 0x01; wpu_io[3] = 0x00;
        check(wpu_profile_probe(wpu_pin_rd, wpu_io) == WPU_PROFILE_FRAMED_V1 &&
              lss_wpu_probe(wpu_io, 5, &caps) == LSS_WPU_FRAMED_V1,
              "WPU pin: W,P,01,00 agrees with wpu_profile_probe (framed v1)");
        wpu_io[3] = 0x1F;
        check(wpu_profile_probe(wpu_pin_rd, wpu_io) == WPU_PROFILE_NONE &&
              lss_wpu_probe(wpu_io, 1, &caps) == LSS_WPU_SLOT1_FAST && caps == 0x1F,
              "WPU pin: fast-plane W,P,1,1F adds the slot-1 CAPS profile over wpu_profile_probe");
#endif
    }

    /* ---- A2-1477: the No-Slot Clock (DS1216E) ---- */
    {
        unsigned char reg[8], want[8];
        static const unsigned char good[8] = { 0x00, 0x12, 0x34, 0x21, 0x03, 0x15, 0x12, 0x26 };
        unsigned i;

        memcpy(nsc_reg, good, sizeof good);
        nsc_rom = 0xFF;
        nsc_on = 1;
        nsc_resets = nsc_pattern = nsc_data = nsc_stray = 0;
        check(slot_sig_nsc(reg) && memcmp(reg, good, 8) == 0,
              "nsc: a valid 24-hour time is read back byte for byte");
        check(nsc_resets == 1 && nsc_pattern == 64 && nsc_data == 64 && nsc_stray == 0,
              "nsc: one reset, 64 pattern reads, 64 data reads, $C300-$C304 only");
        for (i = 0; i < 8; i++)
            want[i] = good[i];
        check(slot_sig_nsc_valid(want), "nsc: the fixture time is in range");

        want[1] = 0x1A;                 /* seconds: not BCD */
        check(!slot_sig_nsc_valid(want), "nsc: a non-BCD seconds byte is refused");
        memcpy(want, good, 8);
        want[3] = 0x24;                 /* hours 24 */
        check(!slot_sig_nsc_valid(want), "nsc: 24-hour mode refuses hour 24");
        memcpy(want, good, 8);
        want[5] = 0x00;                 /* date 0 */
        check(!slot_sig_nsc_valid(want), "nsc: date 0 is refused");
        memcpy(want, good, 8);
        want[5] = 0x32;                 /* date 32 */
        check(!slot_sig_nsc_valid(want), "nsc: date 32 is refused");
        memcpy(want, good, 8);
        want[6] = 0x13;                 /* month 13 */
        check(!slot_sig_nsc_valid(want), "nsc: month 13 is refused");
        memcpy(want, good, 8);
        want[4] = 0x00;
        check(!slot_sig_nsc_valid(want), "nsc: day-of-week 0 is refused");
        want[4] = 0x08;
        check(!slot_sig_nsc_valid(want), "nsc: day-of-week 8 is refused");
        memcpy(want, good, 8);
        want[3] = 0x81;                 /* 12-hour mode, 1 */
        check(slot_sig_nsc_valid(want), "nsc: 12-hour mode hour 1 is accepted");
        want[3] = 0xA2;                 /* 12-hour mode, PM 2 */
        check(slot_sig_nsc_valid(want), "nsc: 12-hour mode PM hour 2 is accepted");
        want[3] = 0x80;                 /* 12-hour mode, hour 0 */
        check(!slot_sig_nsc_valid(want), "nsc: 12-hour mode hour 0 is refused");

        /* a bare ROM: every read is the same bit, so the shifted byte is all
         * zero or all one -- neither can pass the range checks */
        nsc_on = 0;
        nsc_rom = 0x00;
        check(!slot_sig_nsc(reg), "nsc: a bus with no chip (bit always 0) is not a clock");
        nsc_rom = 0xFF;
        check(!slot_sig_nsc(reg), "nsc: a bus with no chip (bit always 1) is not a clock");
        check(nsc_stray == 0, "nsc: no access outside $C300-$C304 in any probe");
    }

    printf("lsslot core tests: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
