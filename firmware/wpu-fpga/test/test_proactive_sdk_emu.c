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

#define GUEST_BASE 0x1000u       /* card/absent SDK guest image (A2-1889
                                  * relocation: the SDK grew the image past
                                  * the old 0x3000/0x3FEF layout) */
#define GUEST_BASE_TRACE 0x1000u /* trace image shares the low base */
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

static int guest_exec_at(const char *path, int with_card, uint16_t base,
                         uint64_t *cycles, uint64_t *engine)
{
    static uint8_t image[GUEST_MAX];
    FILE *f;
    size_t got;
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
    memcpy(&B.main_ram[base], image, got);
    if (base == GUEST_BASE_TRACE) {
        /* the trace image lives below the armed window and the low
         * out-of-window writes ($3Fxx); its gate lives at $3FFE too */
        B.main_ram[0x3FFE] = 0xC0u;
    } else {
        /* card mode: set the guest's presence gate; absent mode leaves 0 */
        B.main_ram[0x3FFE] = with_card ? 0xC0u : 0x00u;
    }

    B.cpu = vrEmu6502New(CPU_W65C02, vbus_read, vbus_write);
    B.cpu_ticks = 0u;
    B.engine_ticks = 0u;
    vrEmu6502SetPC(B.cpu, base);
    guard = 0u;
    /* the trace guest pays software 32-bit modulo per event (~12k
     * cycles), so it needs a much larger budget than the 256-byte guest */
    {
    const uint64_t limit = (base == GUEST_BASE_TRACE) ? 500000000u
                                                      : 4000000u;
    while (guard < limit) {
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
    if (guard >= limit) {
        fprintf(stderr, "sdk-emu: guard expired (guest did not park)\n");
        vrEmu6502Destroy(B.cpu);
        B.cpu = NULL;
        return 1;
    }
    }
    vrEmu6502Destroy(B.cpu);
    B.cpu = NULL;
    if (cycles != NULL) {
        *cycles = B.cpu_ticks;
    }
    if (engine != NULL) {
        *engine = B.engine_ticks;
    }
    return 0;
}

static int guest_exec(const char *path, int with_card, uint64_t *cycles,
                      uint64_t *engine)
{
    return guest_exec_at(path, with_card, GUEST_BASE, cycles, engine);
}

static int run_guest(const char *path, int with_card)
{
    uint32_t expect;
    uint32_t crc;
    uint8_t via_hw;
    uint8_t present;
    uint8_t dirty0;
    uint8_t magic;
    uint8_t neg_bitmap;
    uint8_t neg_crc;
    uint8_t neg_count;
    uint64_t cycles = 0u;
    uint64_t engine = 0u;

    if (guest_exec(path, with_card, &cycles, &engine) != 0) {
        return 1;
    }

    crc = (uint32_t)B.main_ram[0x0300] |
          ((uint32_t)B.main_ram[0x0301] << 8) |
          ((uint32_t)B.main_ram[0x0302] << 16) |
          ((uint32_t)B.main_ram[0x0303] << 24);
    via_hw = B.main_ram[0x0304];
    present = B.main_ram[0x0305];
    dirty0 = B.main_ram[0x0306];
    magic = B.main_ram[0x030F];
    neg_bitmap = B.main_ram[0x0318];
    neg_crc = B.main_ram[0x0319];
    neg_count = B.main_ram[0x031A];

    {
        uint8_t buf[256];
        uint32_t i;
        for (i = 0u; i < sizeof(buf); i++) {
            buf[i] = guest_byte(i);
        }
        expect = a2f_pro_crc32(buf, (uint32_t)sizeof(buf));
    }

    printf("sdk-emu %-6s: pc=halted crc=%08x expect=%08x via_hw=%u present=%u "
           "dirty0=%02x magic=%02x negbit=%02x negcrc=%02x negn=%u "
           "cycles=%llu engine=%llu\n",
           with_card ? "card" : "absent", crc, expect,
           via_hw, present, dirty0, magic, neg_bitmap, neg_crc, neg_count,
           (unsigned long long)cycles, (unsigned long long)engine);

    if (crc != expect || magic != 0x5Au) {
        fprintf(stderr, "sdk-emu: FAIL (crc/magic)\n");
        return 1;
    }
    /* A2-1911: every unsupported sequence fell back to software and the
     * fallback CRC matched the local final-memory software CRC. */
    if (neg_bitmap != 0u || neg_crc != 0x5Au || neg_count != 8u) {
        fprintf(stderr, "sdk-emu: FAIL (A2-1911 negative battery: "
                        "bitmap=%02x crc=%02x count=%u)\n",
                neg_bitmap, neg_crc, neg_count);
        return 1;
    }
    if (with_card) {
        if (present != 1u || via_hw != 1u || dirty0 != 0x0Fu ||
            engine == 0u) {
            fprintf(stderr, "sdk-emu: FAIL (card path not taken: present=%u "
                            "via_hw=%u dirty0=%02x eng=%llu)\n",
                    present, via_hw, dirty0, (unsigned long long)engine);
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

/* A2-1889: replay the held-out trace image and compare the guest's
 * decoded CRC + counters with the generator's expectations (the same
 * values the RTL throughput tb matched). */
static int rd_hex1(const char *path, uint32_t *out)
{
    FILE *f = fopen(path, "r");
    unsigned v = 0u;
    if (f == NULL) {
        return -1;
    }
    if (fscanf(f, "%x", &v) != 1) {
        fclose(f);
        return -1;
    }
    fclose(f);
    *out = (uint32_t)v;
    return 0;
}

static int run_trace(const char *path)
{
    const char *base = "build/proactive-vectors/heldout/";
    char file[128];
    uint32_t e_crc, e_moved, e_hits, e_range, e_drops, e_fifo;
    uint32_t crc, moved, hits, range, drops;
    uint8_t fifo, status, magic;
    uint64_t cycles = 0u;
    uint64_t engine = 0u;

    if (guest_exec_at(path, 1, GUEST_BASE_TRACE, &cycles, &engine) != 0) {
        return 1;
    }
    crc = (uint32_t)B.main_ram[0x0300] | ((uint32_t)B.main_ram[0x0301] << 8) |
          ((uint32_t)B.main_ram[0x0302] << 16) |
          ((uint32_t)B.main_ram[0x0303] << 24);
    moved = (uint32_t)B.main_ram[0x0304] |
            ((uint32_t)B.main_ram[0x0305] << 8) |
            ((uint32_t)B.main_ram[0x0306] << 16) |
            ((uint32_t)B.main_ram[0x0307] << 24);
    hits = (uint32_t)B.main_ram[0x0308] |
           ((uint32_t)B.main_ram[0x0309] << 8) |
           ((uint32_t)B.main_ram[0x030A] << 16) |
           ((uint32_t)B.main_ram[0x030B] << 24);
    range = (uint32_t)B.main_ram[0x030C] |
            ((uint32_t)B.main_ram[0x030D] << 8) |
            ((uint32_t)B.main_ram[0x030E] << 16) |
            ((uint32_t)B.main_ram[0x030F] << 24);
    drops = (uint32_t)B.main_ram[0x0310] |
            ((uint32_t)B.main_ram[0x0311] << 8) |
            ((uint32_t)B.main_ram[0x0312] << 16) |
            ((uint32_t)B.main_ram[0x0313] << 24);
    fifo = B.main_ram[0x0314];
    status = B.main_ram[0x0315];
    magic = B.main_ram[0x031F];

    snprintf(file, sizeof(file), "%sexp_crc.hex", base);
    if (rd_hex1(file, &e_crc) != 0) {
        fprintf(stderr, "sdk-emu trace: cannot read %s\n", file);
        return 1;
    }
    snprintf(file, sizeof(file), "%sexp_moved.hex", base);
    (void)rd_hex1(file, &e_moved);
    snprintf(file, sizeof(file), "%sexp_hits.hex", base);
    (void)rd_hex1(file, &e_hits);
    snprintf(file, sizeof(file), "%sexp_range.hex", base);
    (void)rd_hex1(file, &e_range);
    snprintf(file, sizeof(file), "%sexp_drops.hex", base);
    (void)rd_hex1(file, &e_drops);
    snprintf(file, sizeof(file), "%sexp_fifo.hex", base);
    (void)rd_hex1(file, &e_fifo);

    printf("sdk-emu trace : crc=%08x/%08x moved=%lu/%lu hits=%lu/%lu "
           "range=%lu/%lu drops=%lu/%lu fifo=%u/%lu status=%02x magic=%02x "
           "cycles=%llu engine=%llu\n",
           crc, e_crc, (unsigned long)moved, (unsigned long)e_moved,
           (unsigned long)hits, (unsigned long)e_hits,
           (unsigned long)range, (unsigned long)e_range,
           (unsigned long)drops, (unsigned long)e_drops,
           (unsigned)fifo, (unsigned long)e_fifo, status, magic,
           (unsigned long long)cycles, (unsigned long long)engine);

    /* NOTE: `range` is not an equality oracle here: the guest's own
     * stack/zero-page writes share the snooped bus, so every internal
     * push adds an out-of-window observation on top of the trace's 823.
     * The in-window counts, CRC, drops and fifo are the parity checks. */
    if (crc != e_crc || moved != e_moved || hits != e_hits ||
        drops != e_drops || fifo != (uint8_t)e_fifo ||
        magic != 0x5Au || drops != 0u) {
        fprintf(stderr, "sdk-emu trace: FAIL (parity mismatch: "
                        "range=%lu/%lu guest overhead included)\n",
                (unsigned long)range, (unsigned long)e_range);
        return 1;
    }
    printf("sdk-emu trace: PASS (guest decode == generator expectations; "
           "range=%lu vs tape %lu incl. guest stack traffic)\n",
           (unsigned long)range, (unsigned long)e_range);
    return 0;
}

/* A2-3771: 8 x 512 B sequential-read chain guest.  The HW result must
 * match an independent host CRC32 over the same evolving pattern, the
 * cumulative TOTAL must be 4096, and the engine must have drained all
 * 4096 observed writes.  Prints the measured 65C02 cycle total so the
 * SDK transport path can be compared directly. */
static int run_chain(const char *path)
{
    uint32_t expect;
    uint32_t crc, total;
    uint8_t via_hw, present, dirty0, blocks, magic;
    uint8_t buf[4096];
    uint8_t v = 1u;
    uint32_t i;
    uint32_t expected_total;
    uint64_t cycles = 0u;
    uint64_t engine = 0u;

    if (guest_exec(path, 1, &cycles, &engine) != 0) {
        return 1;
    }
    crc = (uint32_t)B.main_ram[0x0300] |
          ((uint32_t)B.main_ram[0x0301] << 8) |
          ((uint32_t)B.main_ram[0x0302] << 16) |
          ((uint32_t)B.main_ram[0x0303] << 24);
    via_hw = B.main_ram[0x0304];
    present = B.main_ram[0x0305];
    total = (uint32_t)B.main_ram[0x0306] |
            ((uint32_t)B.main_ram[0x0307] << 8) |
            ((uint32_t)B.main_ram[0x0308] << 16) |
            ((uint32_t)B.main_ram[0x0309] << 24);
    dirty0 = B.main_ram[0x030A];
    blocks = B.main_ram[0x030B];
    magic = B.main_ram[0x030F];

    if (blocks == 0u || blocks > 8u) {
        fprintf(stderr, "sdk-emu chain: FAIL bad block count %u\n", blocks);
        return 1;
    }
    expected_total = (uint32_t)blocks * 512u;
    for (i = 0u; i < expected_total; i++) {
        buf[i] = v;
        v = (uint8_t)((uint8_t)(v << 1) ^ (uint8_t)(v >> 7) ^ 0x3Du);
    }
    expect = a2f_pro_crc32(buf, expected_total);

    printf("sdk-emu chain : pc=halted crc=%08x expect=%08x via_hw=%u "
           "present=%u total=%lu dirty0=%02x blocks=%u magic=%02x "
           "cycles=%llu engine=%llu\n",
           crc, expect, via_hw, present, (unsigned long)total, dirty0,
           blocks, magic, (unsigned long long)cycles,
           (unsigned long long)engine);

    if (crc != expect || magic != 0x5Au || present != 1u || via_hw != 1u ||
        total != expected_total || dirty0 != 0xFFu ||
        engine != expected_total) {
        fprintf(stderr, "sdk-emu chain: FAIL (crc=%08x/%08x magic=%02x "
                        "present=%u via_hw=%u total=%lu/%lu dirty0=%02x "
                        "blocks=%u engine=%llu/%lu)\n",
                crc, expect, magic, present, via_hw, (unsigned long)total,
                (unsigned long)expected_total, dirty0, blocks,
                (unsigned long long)engine, (unsigned long)expected_total);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s IMAGE.bin card|absent|trace|chain\n",
                argv[0]);
        return 2;
    }
    if (strcmp(argv[2], "card") == 0) {
        return run_guest(argv[1], 1);
    }
    if (strcmp(argv[2], "absent") == 0) {
        return run_guest(argv[1], 0);
    }
    if (strcmp(argv[2], "trace") == 0) {
        return run_trace(argv[1]);
    }
    if (strcmp(argv[2], "chain") == 0) {
        return run_chain(argv[1]);
    }
    fprintf(stderr, "sdk-emu: mode must be card, absent, trace or chain\n");
    return 2;
}
