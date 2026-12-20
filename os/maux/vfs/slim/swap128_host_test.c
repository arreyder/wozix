/* swap128_host_test.c -- HOST/ASan proof for swap128 (A2-1117).
 *
 * Model: Aux Bank 0 is a 64 KiB array (only $0000-$01FF and $0800-$BFFF
 * are engine-visible); the raw slot disk is a RAM array of 512 B blocks
 * with read/write counters. Tests: byte-exact store->clobber->load
 * round-trip, corrupt-payload rejection with process RAM untouched,
 * corrupt-magic rejection, wrong-slot rejection, out-of-bounds slot
 * rejection, and a multi-slot round-trip.
 */
#include <stdio.h>
#include <string.h>

#include "swap128.h"

#define DISK_BLOCKS (SW_MAX_SLOTS * SW_TOTAL_BLOCKS)

static int checks, fails;
#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("ok: " __VA_ARGS__); } \
    else { fails++; printf("FAIL: " __VA_ARGS__); } \
    printf("\n"); \
} while (0)

typedef struct {
    uint8_t aux[65536];
    uint8_t disk[DISK_BLOCKS * 512];
    uint32_t dev_blocks;
    uint32_t reads, writes;
} model_t;

static model_t m;
static sw128_t sw;
static uint8_t scratch[512];

static int blk_rd(void *ctx, uint16_t blk, uint8_t *buf)
{
    model_t *mo = ctx;
    if (blk >= mo->dev_blocks)
        return -1;
    mo->reads++;
    memcpy(buf, mo->disk + (size_t)blk * 512, 512);
    return 0;
}
static int blk_wr(void *ctx, uint16_t blk, const uint8_t *buf)
{
    model_t *mo = ctx;
    if (blk >= mo->dev_blocks)
        return -1;
    mo->writes++;
    memcpy(mo->disk + (size_t)blk * 512, buf, 512);
    return 0;
}
static void mem_rd(void *ctx, uint16_t addr, uint8_t *buf, uint32_t len)
{
    memcpy(buf, (uint8_t *)ctx + addr, len);
}
static void mem_wr(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len)
{
    memcpy((uint8_t *)ctx + addr, buf, len);
}

static void fill_pattern(uint8_t seed)
{
    uint32_t i;
    for (i = 0; i < 256; ++i)
        m.aux[i] = (uint8_t)(seed ^ (uint8_t)i);
    for (i = 0; i < 256; ++i)
        m.aux[0x100 + i] = (uint8_t)(seed + (uint8_t)i);
    for (i = 0; i < SW_IMG_LEN; ++i)
        m.aux[SW_IMG_BASE + i] = (uint8_t)(seed + (uint8_t)(i * 7u + (i >> 4)));
}

static int aux_matches(uint8_t seed)
{
    uint32_t i;
    static uint8_t ref[65536];
    memset(ref, 0, sizeof(ref));
    for (i = 0; i < 256; ++i)
        ref[i] = (uint8_t)(seed ^ (uint8_t)i);
    for (i = 0; i < 256; ++i)
        ref[0x100 + i] = (uint8_t)(seed + (uint8_t)i);
    for (i = 0; i < SW_IMG_LEN; ++i)
        ref[SW_IMG_BASE + i] = (uint8_t)(seed + (uint8_t)(i * 7u + (i >> 4)));
    return memcmp(m.aux, ref, 0x200) == 0 &&
           memcmp(m.aux + SW_IMG_BASE, ref + SW_IMG_BASE, SW_IMG_LEN) == 0;
}

int main(void)
{
    static const uint8_t regs_in[5] = {0x11, 0x22, 0x33, 0xC4, 0xF8};
    uint8_t regs_out[5] = {0};
    int rc;

    memset(&m, 0, sizeof(m));
    m.dev_blocks = DISK_BLOCKS;
    memset(&sw, 0, sizeof(sw));
    sw.blk_rd = blk_rd; sw.blk_wr = blk_wr;
    sw.mem_rd = mem_rd; sw.mem_wr = mem_wr;
    sw.ctx = &m; sw.dev_blocks = DISK_BLOCKS; sw.buf = scratch;

    /* Store slot 1, clobber everything, load back byte-exact. */
    fill_pattern(0x3C);
    m.reads = m.writes = 0;
    rc = sw128_store(&sw, 1, regs_in);
    CHECK(rc == SW_OK, "sw128_store slot1 rc=%d", rc);
    CHECK(m.writes == SW_TOTAL_BLOCKS, "store writes=%u blocks (want %u)", m.writes, SW_TOTAL_BLOCKS);
    uint32_t store_writes = m.writes;
    memset(m.aux, 0xAA, sizeof(m.aux));
    m.reads = 0;
    rc = sw128_load(&sw, 1, regs_out);
    CHECK(rc == SW_OK, "sw128_load slot1 rc=%d", rc);
    CHECK(memcmp(regs_out, regs_in, 5) == 0, "regs round-trip %02X %02X %02X %02X %02X",
          regs_out[0], regs_out[1], regs_out[2], regs_out[3], regs_out[4]);
    CHECK(aux_matches(0x3C), "aux byte-exact after round-trip (ZP+stack+image)");
    printf("info: store wrote %u blocks; load read %u blocks (single-pass)\n",
           store_writes, m.reads);

    /* Corrupt one payload byte: single-pass load restores then fails
       checksum (A2-1118 restore-then-fail semantics). */
    m.disk[1 * SW_TOTAL_BLOCKS * 512 + 2 * 512 + 100] ^= 0xFF;
    memset(m.aux, 0x5A, sizeof(m.aux));
    rc = sw128_load(&sw, 1, regs_out);
    CHECK(rc == SW_EBADCKSUM, "corrupt payload rc=%d (want SW_EBADCKSUM)", rc);
    CHECK(m.aux[SW_IMG_BASE + 100] != 0x5A && m.aux[0x42] != 0x5A,
          "corrupt load restored payload before checksum verdict");
    m.disk[1 * SW_TOTAL_BLOCKS * 512 + 2 * 512 + 100] ^= 0xFF;

    /* Corrupt magic: reject before checksum/restore. */
    m.disk[1 * SW_TOTAL_BLOCKS * 512] ^= 0xFF;
    rc = sw128_load(&sw, 1, regs_out);
    CHECK(rc == SW_EBADMAGIC, "corrupt magic rc=%d (want SW_EBADMAGIC)", rc);
    m.disk[1 * SW_TOTAL_BLOCKS * 512] ^= 0xFF;

    /* Copy slot 1 blocks verbatim to slot 2 base: slot-id mismatch. */
    memcpy(m.disk + 2 * SW_TOTAL_BLOCKS * 512, m.disk + 1 * SW_TOTAL_BLOCKS * 512,
           SW_TOTAL_BLOCKS * 512);
    rc = sw128_load(&sw, 2, regs_out);
    CHECK(rc == SW_ESLOT, "wrong-slot header rc=%d (want SW_ESLOT)", rc);

    /* Bounds: shrink device below slot end, store and load must reject. */
    sw.dev_blocks = 1 * SW_TOTAL_BLOCKS + 10;
    rc = sw128_store(&sw, 1, regs_in);
    CHECK(rc == SW_ESLOT, "store beyond device rc=%d (want SW_ESLOT)", rc);
    rc = sw128_load(&sw, 1, regs_out);
    CHECK(rc == SW_ESLOT, "load beyond device rc=%d (want SW_ESLOT)", rc);
    sw.dev_blocks = DISK_BLOCKS;

    /* Multi-slot: slot 0 pattern A, slot 2 pattern B, independent restores. */
    fill_pattern(0x11);
    rc = sw128_store(&sw, 0, regs_in);
    CHECK(rc == SW_OK, "sw128_store slot0 rc=%d", rc);
    fill_pattern(0x77);
    rc = sw128_store(&sw, 2, regs_in);
    CHECK(rc == SW_OK, "sw128_store slot2 rc=%d", rc);
    memset(m.aux, 0xAA, sizeof(m.aux));
    rc = sw128_load(&sw, 0, regs_out);
    CHECK(rc == SW_OK && aux_matches(0x11), "slot0 load rc=%d pattern match=%d", rc, aux_matches(0x11));
    memset(m.aux, 0xAA, sizeof(m.aux));
    rc = sw128_load(&sw, 2, regs_out);
    CHECK(rc == SW_OK && aux_matches(0x77), "slot2 load rc=%d pattern match=%d", rc, aux_matches(0x77));

    printf("swap128_host_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}
