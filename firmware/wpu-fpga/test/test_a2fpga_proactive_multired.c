/*
 * test_a2fpga_proactive_multired.c -- A2-3586 multi-reducer suite.
 *
 * Oracle is an independent host loop over the final RAM image. The
 * engine must report sum/xor/nl/zero/hi only for a complete sequential
 * publication (same READY contract as CRC32); conflicting writes
 * (hole, reorder, post-commit overwrite, bank switch) must invalidate
 * and copy nothing (sentinel outputs unchanged).
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_proactive.h"

static int checks;
static int fails;

#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            fails++;                                                         \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

static void wreg(a2f_proactive_t *p, uint8_t idx, uint8_t v)
{
    (void)a2f_pro_port_write(p, A2F_PRO_EXT_IDX, idx);
    (void)a2f_pro_port_write(p, A2F_PRO_EXT_DATA, v);
}

static uint8_t rreg(a2f_proactive_t *p, uint8_t idx)
{
    uint8_t v = 0u;
    (void)a2f_pro_port_write(p, A2F_PRO_EXT_IDX, idx);
    (void)a2f_pro_port_read(p, A2F_PRO_EXT_DATA, &v);
    return v;
}

static uint32_t rreg32(a2f_proactive_t *p, uint8_t base)
{
    return (uint32_t)rreg(p, base) | ((uint32_t)rreg(p, (uint8_t)(base + 1u)) << 8) |
           ((uint32_t)rreg(p, (uint8_t)(base + 2u)) << 16) |
           ((uint32_t)rreg(p, (uint8_t)(base + 3u)) << 24);
}

static void arm(a2f_proactive_t *p, uint16_t base, uint16_t len)
{
    wreg(p, A2F_PRO_REG_BASE_LO, (uint8_t)(base & 0xFFu));
    wreg(p, A2F_PRO_REG_BASE_HI, (uint8_t)(base >> 8));
    wreg(p, A2F_PRO_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    wreg(p, A2F_PRO_REG_LEN_HI, (uint8_t)(len >> 8));
    wreg(p, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
}

static void store(a2f_proactive_t *p, uint8_t *mem, uint16_t base,
                  uint16_t addr, uint8_t data)
{
    mem[addr - base] = data;
    (void)a2f_pro_bus_write(p, addr, data, A2F_PRO_FLAG_WRITE);
    while (a2f_pro_cycle(p) != 0) {
    }
}

static void oracle(const uint8_t *buf, uint32_t len, uint32_t *sum,
                   uint8_t *xor8, uint32_t *nl, uint32_t *zero, uint32_t *hi)
{
    uint32_t i;
    *sum = 0u;
    *xor8 = 0u;
    *nl = 0u;
    *zero = 0u;
    *hi = 0u;
    for (i = 0u; i < len; i++) {
        *sum += buf[i];
        *xor8 = (uint8_t)(*xor8 ^ buf[i]);
        if (buf[i] == 0x0Au) {
            (*nl)++;
        }
        if (buf[i] == 0u) {
            (*zero)++;
        }
        if ((buf[i] & 0x80u) != 0u) {
            (*hi)++;
        }
    }
}

static void check_ready_matches(a2f_proactive_t *dev, const uint8_t *mem,
                                uint16_t len)
{
    uint32_t sum = 0xDEADBEEFu, nl = 0xDEADBEEFu, zero = 0xDEADBEEFu;
    uint32_t hi = 0xDEADBEEFu, osum, onl, ozero, ohi;
    uint8_t x = 0xA5u, ox = 0u;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;

    oracle(mem, len, &osum, &ox, &onl, &ozero, &ohi);
    CHECK(a2f_pro_query(dev, &crc, dirty, &reason) == A2F_PRO_Q_READY);
    CHECK(crc == a2f_pro_crc32(mem, len));
    CHECK(a2f_pro_query_reducers(dev, &sum, &x, &nl, &zero, &hi) ==
          A2F_PRO_Q_READY);
    CHECK(sum == osum && x == ox && nl == onl && zero == ozero && hi == ohi);
    /* register readback agrees with the query API */
    CHECK(rreg32(dev, A2F_PRO_REG_SUM0) == osum);
    CHECK(rreg(dev, A2F_PRO_REG_XOR) == ox);
    CHECK(rreg32(dev, A2F_PRO_REG_NL0) == onl);
    CHECK(rreg32(dev, A2F_PRO_REG_ZERO0) == ozero);
    CHECK(rreg32(dev, A2F_PRO_REG_HI0) == ohi);
    CHECK((rreg(dev, A2F_PRO_REG_CAPS) & A2F_PRO_CAP_MULTIREDUCE) != 0u);
}

static void check_invalid_copies_nothing(a2f_proactive_t *dev)
{
    uint32_t sum = 0xDEADBEEFu, nl = 0xDEADBEEFu, zero = 0xDEADBEEFu;
    uint32_t hi = 0xDEADBEEFu;
    uint8_t x = 0xA5u;

    CHECK(a2f_pro_query_reducers(dev, &sum, &x, &nl, &zero, &hi) !=
          A2F_PRO_Q_READY);
    CHECK(sum == 0xDEADBEEFu && x == 0xA5u && nl == 0xDEADBEEFu &&
          zero == 0xDEADBEEFu && hi == 0xDEADBEEFu);
}

static void test_positive_patterns(void)
{
    static const uint16_t lens[] = {1u, 64u, 512u, 4096u, 16384u};
    a2f_proactive_t dev;
    static uint8_t mem[16384];
    uint16_t li;

    for (li = 0u; li < (uint16_t)(sizeof(lens) / sizeof(lens[0])); li++) {
        uint16_t len = lens[li];
        uint16_t i;
        CHECK(a2f_pro_init(&dev, NULL) == 0);
        arm(&dev, 0x4000u, len);
        for (i = 0u; i < len; i++) {
            /* mixes $00, $0A, high-bit and plain bytes deterministically */
            uint8_t b = (uint8_t)((i % 251u) * 37u + (i / 64u));
            if ((i % 97u) == 0u) {
                b = 0x0Au;
            }
            if ((i % 131u) == 0u) {
                b = 0x00u;
            }
            if ((i % 53u) == 0u) {
                b = (uint8_t)(0x80u | (i & 0x7Fu));
            }
            store(&dev, mem, 0x4000u, (uint16_t)(0x4000u + i), b);
        }
        check_ready_matches(&dev, mem, len);
    }
}

static void test_partial_not_ready(void)
{
    a2f_proactive_t dev;
    uint8_t mem[16];
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 16u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x41u);
    store(&dev, mem, 0x4000u, 0x4001u, 0x0Au);
    check_invalid_copies_nothing(&dev); /* partial: not a snapshot */
}

static void test_conflicting_write_invalidates(void)
{
    a2f_proactive_t dev;
    uint8_t mem[16];
    uint16_t i;

    /* hole: skip address 2 */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 8u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x41u);
    store(&dev, mem, 0x4000u, 0x4001u, 0x42u);
    store(&dev, mem, 0x4000u, 0x4003u, 0x44u); /* conflicting: expected 0x4002 */
    check_invalid_copies_nothing(&dev);

    /* post-commit overwrite after a complete publication */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    for (i = 0u; i < 4u; i++) {
        store(&dev, mem, 0x4000u, (uint16_t)(0x4000u + i), 0x0Au);
    }
    check_ready_matches(&dev, mem, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0xFFu); /* rewrite first byte */
    check_invalid_copies_nothing(&dev);

    /* bank switch mid-publication */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 4u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x41u);
    CHECK(a2f_pro_bank(&dev, 1u) == 0);
    store(&dev, mem, 0x4000u, 0x4001u, 0x42u);
    check_invalid_copies_nothing(&dev);

    /* re-arm resets accumulators (no accumulation across epochs) */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 2u);
    store(&dev, mem, 0x4000u, 0x4000u, 0xFFu);
    store(&dev, mem, 0x4000u, 0x4001u, 0xFFu);
    check_ready_matches(&dev, mem, 2u);
    arm(&dev, 0x4000u, 2u);
    store(&dev, mem, 0x4000u, 0x4000u, 0x01u);
    store(&dev, mem, 0x4000u, 0x4001u, 0x02u);
    check_ready_matches(&dev, mem, 2u);
}

int main(void)
{
    test_positive_patterns();
    test_partial_not_ready();
    test_conflicting_write_invalidates();
    printf("proactive-multired: %d checks, %d failures\n", checks, fails);
    if (fails != 0) {
        return 1;
    }
    printf("proactive-multired: PASS\n");
    return 0;
}
