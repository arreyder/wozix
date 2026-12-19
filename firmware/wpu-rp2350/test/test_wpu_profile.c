/* test_wpu_profile.c — A2-1824 (GH16): shared $C0nX profile decoder.
 *
 * Includes BOTH firmware register maps (wpu_abi.h framed, wpu_mmio.h
 * fast-MMIO) plus sdk/maux/include/wpu_profile.h and proves:
 *   - the pinned decoder constants equal both headers' constants;
 *   - read-only discovery classifies framed / mmio / unknown devices
 *     without issuing a single write;
 *   - the map-declared accessors give mutual exclusion: an MMIO write
 *     can never reach a framed card (and vice versa), and an unknown
 *     device can receive no write at all;
 *   - a real MUL transaction driven only through the decoder returns the
 *     software result, so the decoder can carry SDK traffic (this is
 *     what sdk/maux/common/wpu_offload.c now uses).
 */
#include "wpu_abi.h"
#include "wpu_mmio.h"
#include "wpu_profile.h"

#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

/* --- framed fake --------------------------------------------------------- */
typedef struct {
    uint8_t reg[16];
    unsigned writes;
    unsigned last_write;
} framed_fake_t;

static uint8_t framed_rd(void *ctx, unsigned off)
{
    framed_fake_t *f = (framed_fake_t *)ctx;
    return off < 16u ? f->reg[off] : 0xFFu;
}

static void framed_wr(void *ctx, unsigned off, uint8_t val)
{
    framed_fake_t *f = (framed_fake_t *)ctx;
    f->writes++;
    f->last_write = off;
    if (off < 16u)
        f->reg[off] = val;
}

/* --- mmio fake (the real portable model) --------------------------------- */
typedef struct {
    wpu_mmio_t m;
    unsigned writes;
} mmio_fake_t;

static uint8_t mmio_rd(void *ctx, unsigned off)
{
    mmio_fake_t *f = (mmio_fake_t *)ctx;
    return wpu_mmio_read(&f->m, off);
}

static void mmio_wr(void *ctx, unsigned off, uint8_t val)
{
    mmio_fake_t *f = (mmio_fake_t *)ctx;
    f->writes++;
    wpu_mmio_write(&f->m, off, val);
}

/* --- pinned constants ---------------------------------------------------- */
static void check_constants(void)
{
    CHECK(WPU_PROF_MAGIC == WPU_MAGIC0);
    CHECK(WPU_PROF_MAGIC == WPU_ID_VALUE);
    CHECK(WPU_PROF_FRAMED_ID1 == WPU_MAGIC1);
    CHECK(WPU_PROF_FRAMED_ABI == WPU_ABI_VERSION);
    CHECK(WPU_PROF_F_ID0 == WPU_REG_ID);
    CHECK(WPU_PROF_F_ID1 == 0x1u);
    CHECK(WPU_PROF_F_ABI == WPU_REG_ABI);
    CHECK(WPU_PROF_F_STATUS == WPU_REG_STATUS);
    CHECK(WPU_PROF_F_CTRL == WPU_REG_CTRL);
    CHECK(WPU_PROF_F_TX == WPU_REG_TX);
    CHECK(WPU_PROF_F_IRQ == WPU_REG_IRQ);
    CHECK(WPU_PROF_F_SCRATCH == WPU_REG_SCRATCH);
    CHECK(WPU_PROF_MMIO_READY == WPU_STATUS_READY);
    CHECK(WPU_PROF_MMIO_ERR == WPU_STATUS_ERR);
    CHECK(WPU_PROF_M_ID == WPU_MMIO_REG_ID);
    CHECK(WPU_PROF_M_STATUS == WPU_MMIO_REG_STATUS);
    CHECK(WPU_PROF_M_CTRL == WPU_MMIO_REG_CTRL);
    CHECK(WPU_PROF_M_FEED == WPU_MMIO_REG_FEED);
    CHECK(WPU_PROF_M_A0 == WPU_MMIO_REG_A0);
    CHECK(WPU_PROF_M_B0 == WPU_MMIO_REG_B0);
    CHECK(WPU_PROF_M_R0 == WPU_MMIO_REG_R0);
    CHECK(strcmp(wpu_profile_name(WPU_PROFILE_FRAMED_V1), "framed-v1") == 0);
    CHECK(strcmp(wpu_profile_name(WPU_PROFILE_MMIO_V1), "mmio-v1") == 0);
    CHECK(strcmp(wpu_profile_name(WPU_PROFILE_NONE), "none") == 0);
}

static void test_framed(void)
{
    framed_fake_t f;
    wpu_profile_dev_t d;
    unsigned off;

    memset(&f, 0, sizeof f);
    f.reg[WPU_PROF_F_ID0] = 0x57u;
    f.reg[WPU_PROF_F_ID1] = 0x50u;
    f.reg[WPU_PROF_F_ABI] = 0x01u;
    f.reg[WPU_PROF_F_ABI + 1u] = 0x00u;

    CHECK(wpu_profile_bind(&d, framed_rd, framed_wr, &f) == 0);
    CHECK(d.profile == WPU_PROFILE_FRAMED_V1);
    /* Discovery is read-only: not one write reached the card. */
    CHECK(f.writes == 0u);
    CHECK(wpu_profile_probe(framed_rd, &f) == WPU_PROFILE_FRAMED_V1);
    CHECK(f.writes == 0u);

    /* MMIO traffic on a framed card is refused at the decoder, for every
     * MMIO-writable offset (this is the GH16 mutual exclusion). */
    for (off = 0u; off < 16u; off++)
        CHECK(wpu_profile_mmio_write(&d, off, 0x5Au) == -1);
    CHECK(f.writes == 0u);

    /* Framed writes are allowed on the framed profile. */
    CHECK(wpu_profile_framed_write(&d, WPU_PROF_F_CTRL,
                                   WPU_REG_CTRL_SOFT_RESET) == 0);
    CHECK(f.writes == 1u && f.last_write == WPU_PROF_F_CTRL);
    CHECK(wpu_profile_framed_write(&d, WPU_PROF_F_TX, 0xAAu) == 0);
    CHECK(wpu_profile_framed_write(&d, WPU_PROF_F_IRQ, 0x01u) == 0);
    CHECK(wpu_profile_framed_write(&d, WPU_PROF_F_SCRATCH, 0x5Au) == 0);
    CHECK(f.writes == 4u);
    /* Read-only framed slots and out-of-range offsets are refused. */
    CHECK(wpu_profile_framed_write(&d, WPU_PROF_F_STATUS, 0x00u) == -1);
    CHECK(wpu_profile_framed_write(&d, WPU_PROF_F_ID0, 0x00u) == -1);
    CHECK(wpu_profile_framed_write(&d, 16u, 0x00u) == -1);
    CHECK(f.writes == 4u);

    /* Reads pass through for the matching map only. */
    {
        uint8_t v = 0;
        CHECK(wpu_profile_framed_read(&d, WPU_PROF_F_ID0, &v) == 0 &&
              v == 0x57u);
        CHECK(wpu_profile_framed_read(&d, 15u, &v) == 0);
        CHECK(wpu_profile_framed_read(&d, 16u, &v) == -1);
        CHECK(wpu_profile_mmio_read(&d, WPU_PROF_M_CTRL, &v) == -1);
    }

    /* Wrong ABI / wrong ID1 are NOT framed: NONE means no writes. */
    f.reg[WPU_PROF_F_ABI] = 0x02u;
    CHECK(wpu_profile_probe(framed_rd, &f) == WPU_PROFILE_NONE);
    f.reg[WPU_PROF_F_ABI] = 0x01u;
    f.reg[WPU_PROF_F_ID1] = 0x00u;
    CHECK(wpu_profile_probe(framed_rd, &f) == WPU_PROFILE_NONE);
    f.reg[WPU_PROF_F_ID1] = 0x51u;
    CHECK(wpu_profile_probe(framed_rd, &f) == WPU_PROFILE_NONE);
}

static void test_mmio(void)
{
    mmio_fake_t f;
    wpu_profile_dev_t d;
    uint8_t v = 0;
    unsigned off;

    memset(&f, 0, sizeof f);
    wpu_mmio_reset(&f.m);

    CHECK(wpu_profile_bind(&d, mmio_rd, mmio_wr, &f) == 0);
    CHECK(d.profile == WPU_PROFILE_MMIO_V1);
    CHECK(f.writes == 0u);

    /* Framed writes on an MMIO card are refused at the decoder, for
     * every framed-writable offset. */
    for (off = 0u; off < 16u; off++)
        CHECK(wpu_profile_framed_write(&d, off, 0x5Au) == -1);
    CHECK(f.writes == 0u);
    /* ID/STATUS are read-only in the MMIO map too. */
    CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_ID, 0x00u) == -1);
    CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_STATUS, 0x00u) == -1);
    CHECK(wpu_profile_mmio_write(&d, 16u, 0x00u) == -1);
    CHECK(f.writes == 0u);

    /* Real MUL transaction through the decoder only. */
    {
        uint32_t a = 0x00001000u, b = 0x00000200u;
        uint32_t got = 0u;
        CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_A0, (uint8_t)a) == 0);
        CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_A0 + 1u, (uint8_t)(a >> 8)) == 0);
        CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_A0 + 2u, (uint8_t)(a >> 16)) == 0);
        CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_A0 + 3u, (uint8_t)(a >> 24)) == 0);
        CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_B0, (uint8_t)b) == 0);
        CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_B0 + 1u, (uint8_t)(b >> 8)) == 0);
        CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_B0 + 2u, (uint8_t)(b >> 16)) == 0);
        CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_B0 + 3u, (uint8_t)(b >> 24)) == 0);
        CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_CTRL, 0x80u | WPU_OP_MUL) == 0);
        CHECK(wpu_profile_mmio_read(&d, WPU_PROF_M_STATUS, &v) == 0);
        CHECK((v & WPU_STATUS_READY) != 0u);
        for (unsigned i = 0; i < 4u; i++) {
            CHECK(wpu_profile_mmio_read(&d, WPU_PROF_M_R0 + i, &v) == 0);
            got |= (uint32_t)v << (8u * i);
        }
        CHECK(got == wpu_sw_mul32(a, b));
        CHECK(got == 0x00200000u);
        CHECK(wpu_profile_framed_read(&d, WPU_PROF_F_ID0, &v) == -1);
    }

    /* An MMIO card that is not READY is NONE (fail-safe, no writes). */
    wpu_mmio_reset(&f.m);
    f.m.regs[WPU_MMIO_REG_STATUS] = 0x00u;
    CHECK(wpu_profile_probe(mmio_rd, &f) == WPU_PROFILE_NONE);
    f.m.regs[WPU_MMIO_REG_STATUS] = 0x81u;   /* READY|ERR */
    CHECK(wpu_profile_probe(mmio_rd, &f) == WPU_PROFILE_MMIO_V1);
    f.m.regs[WPU_MMIO_REG_STATUS] = 0x82u;   /* reserved bit set */
    CHECK(wpu_profile_probe(mmio_rd, &f) == WPU_PROFILE_NONE);
}

static void test_unbound(void)
{
    wpu_profile_dev_t d;
    uint8_t v = 0;
    framed_fake_t f;
    unsigned off;

    memset(&f, 0, sizeof f);
    f.reg[0] = 0x51u;                        /* not 'W' */
    CHECK(wpu_profile_bind(&d, framed_rd, framed_wr, &f) == -1);
    CHECK(d.profile == WPU_PROFILE_NONE);
    for (off = 0u; off < 16u; off++) {
        CHECK(wpu_profile_mmio_write(&d, off, 0x81u) == -1);
        CHECK(wpu_profile_framed_write(&d, off, 0x00u) == -1);
        CHECK(wpu_profile_mmio_read(&d, off, &v) == -1);
        CHECK(wpu_profile_framed_read(&d, off, &v) == -1);
    }
    CHECK(f.writes == 0u);
    CHECK(wpu_profile_probe(NULL, &f) == WPU_PROFILE_NONE);
}

int main(void)
{
    check_constants();
    test_framed();
    test_mmio();
    test_unbound();
    printf("test_wpu_profile: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
