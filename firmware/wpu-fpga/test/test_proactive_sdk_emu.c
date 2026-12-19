/*
 * test_proactive_sdk_emu.c -- run the 65C02 SDK guest image in the
 * vrEmu6502 //e-lite harness (A2-1868):
 *
 *   test_proactive_sdk_emu IMAGE.bin card     card model behind the bus
 *   test_proactive_sdk_emu IMAGE.bin absent   open-bus (no card)
 *
 * The guest arms/queries through the real SDK review of the register
 * sequence, publishes 256 bytes through normal stores, and parks in a
 * self-loop.  This runner compares its result cells against the C
 * model's oracle and checks which path ran (hardware vs fail-closed
 * software).
 */
#include <stdio.h>
#include <string.h>

#include "bench_proactive_cases.h"

#define GUEST_BASE 0x3000u
#define GUEST_MAX  0x2000u

static bh_dev_t g_absent_dev; /* open-bus card: no ID, no snoop */

static int awin_read(bh_dev_t *d, uint8_t off, uint8_t *out)
{
    (void)d;
    (void)off;
    *out = 0xFFu; /* open bus */
    return 0;
}

static int awin_write(bh_dev_t *d, uint8_t off, uint8_t val)
{
    (void)d;
    (void)off;
    (void)val;
    return 0;
}

static int abusy(bh_dev_t *d)
{
    (void)d;
    return 0;
}

static void atick(bh_dev_t *d)
{
    (void)d;
}

static uint8_t guest_byte(uint32_t i)
{
    return (uint8_t)(i * 7u + 3u);
}

static int run_guest(const char *path, int with_card)
{
    static uint8_t image[GUEST_MAX];
    FILE *f;
    size_t got;
    uint32_t expect;
    uint32_t crc;
    uint8_t via_hw;
    uint8_t present;
    uint8_t dirty0;
    uint8_t magic;
    uint64_t guard;

    f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "sdk-emu: cannot open %s\n", path);
        return 1;
    }
    got = fread(image, 1u, sizeof(image), f);
    fclose(f);
    if (got == 0u || got > 0x2000u) {
        fprintf(stderr, "sdk-emu: bad image size %zu\n", got);
        return 1;
    }

    if (with_card) {
        pro_mem_init();
    } else {
        g_absent_dev.win_read = awin_read;
        g_absent_dev.win_write = awin_write;
        g_absent_dev.busy = abusy;
        g_absent_dev.tick = atick;
        g_absent_dev.ctx = NULL;
        g_absent_dev.snoop = NULL;
        bh_default_dev = &g_absent_dev;
        mem_init();
    }
    memcpy(&B.main_ram[GUEST_BASE], image, got);
    /* card mode: set the guest's presence gate; absent mode leaves 0 */
    B.main_ram[0x3FFE] = with_card ? 0xC0u : 0x00u;

    B.cpu = vrEmu6502New(CPU_W65C02, vbus_read, vbus_write);
    B.cpu_ticks = 0u;
    B.engine_ticks = 0u;
    vrEmu6502SetPC(B.cpu, GUEST_BASE);
    guard = 0u;
    while (guard < 4000000u) {
        uint16_t before;
        guard++;
        if (B.dev != NULL && B.dev->busy != NULL &&
            B.dev->busy((struct bh_dev *)B.dev)) {
            B.dev->tick((struct bh_dev *)B.dev);
            B.engine_ticks++;
            continue;
        }
        before = vrEmu6502GetPC(B.cpu);
        /* vrEmu6502Tick advances one cycle, so detect the guest's parking
         * spot structurally: JMP to its own address. */
        if (B.main_ram[before] == 0x4Cu &&
            B.main_ram[before + 1u] == (uint8_t)(before & 0xFFu) &&
            B.main_ram[before + 2u] == (uint8_t)(before >> 8)) {
            break;
        }
        vrEmu6502Tick(B.cpu);
        B.cpu_ticks++;
    }
    vrEmu6502Destroy(B.cpu);
    B.cpu = NULL;

    crc = (uint32_t)B.main_ram[0x0300] |
          ((uint32_t)B.main_ram[0x0301] << 8) |
          ((uint32_t)B.main_ram[0x0302] << 16) |
          ((uint32_t)B.main_ram[0x0303] << 24);
    via_hw = B.main_ram[0x0304];
    present = B.main_ram[0x0305];
    dirty0 = B.main_ram[0x0306];
    magic = B.main_ram[0x030F];

    {
        uint8_t buf[256];
        uint32_t i;
        for (i = 0u; i < sizeof(buf); i++) {
            buf[i] = guest_byte(i);
        }
        expect = a2f_pro_crc32(buf, (uint32_t)sizeof(buf));
    }

    printf("sdk-emu %-6s: pc=%s crc=%08x expect=%08x via_hw=%u present=%u "
           "dirty0=%02x magic=%02x cycles=%llu engine=%llu\n",
           with_card ? "card" : "absent",
           (guard < 4000000u) ? "halted" : "GUARD", crc, expect,
           via_hw, present, dirty0, magic,
           (unsigned long long)B.cpu_ticks,
           (unsigned long long)B.engine_ticks);

    if (crc != expect || magic != 0x5Au) {
        fprintf(stderr, "sdk-emu: FAIL (crc/magic)\n");
        return 1;
    }
    if (with_card) {
        if (present != 1u || via_hw != 1u || dirty0 != 0x0Fu ||
            B.engine_ticks == 0u) {
            fprintf(stderr, "sdk-emu: FAIL (card path not taken: present=%u "
                            "via_hw=%u dirty0=%02x eng=%llu)\n",
                    present, via_hw, dirty0,
                    (unsigned long long)B.engine_ticks);
            return 1;
        }
    } else {
        if (present != 0u || via_hw != 0u || dirty0 != 0x0Fu) {
            fprintf(stderr, "sdk-emu: FAIL (software path not taken: "
                            "present=%u via_hw=%u dirty0=%02x)\n",
                    present, via_hw, dirty0);
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s IMAGE.bin card|absent\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[2], "card") == 0) {
        return run_guest(argv[1], 1);
    }
    if (strcmp(argv[2], "absent") == 0) {
        return run_guest(argv[1], 0);
    }
    fprintf(stderr, "sdk-emu: mode must be card or absent\n");
    return 2;
}
