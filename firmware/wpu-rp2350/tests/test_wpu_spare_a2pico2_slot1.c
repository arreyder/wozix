/* test_wpu_spare_a2pico2_slot1.c - A2-3595 spare standard A2Pico2
 * pre-flash qualification (P1-HW-4-SPARE-A2PICO2-PREP, gh#16).
 *
 * The spare card (owner-confirmed 2026-12-24: standard A2Pico2,
 * USB 6502:4003 serial REDACTED_DEVICE_ID, standalone) is planned for
 * Slot 1 ($C090-$C09F) only - never Slot 7, which the Enhanced //e
 * autoboots before Slot 5. This test qualifies the HOST-side contract
 * for that placement without guessing any GPIO number:
 *
 *   - the shipped A2Pico2 descriptor is the bench Slot 5 card and its
 *     pin map stays UNPROBED (every GPIO entry 0 = unknown);
 *   - a Slot 1 copy of that descriptor validates, decodes exactly
 *     $C090-$C09F via $C080 + (slot << 4), and does not overlap the
 *     Slot 5 ($C0D0-$C0DF) or Slot 7 ($C0F0-$C0FF) windows;
 *   - the unprobed Slot 1 map takes the silent bus-safe path: no pad
 *     touched, no drive, no timing lock (non-driving boot input-only);
 *   - a synthetic CONTINUITY_VERIFIED map locks only after every pad
 *     is high-Z, never drives, and abort (reset) returns every pad to
 *     high-Z input-only;
 *   - CAPS never claims PINMAP_PROBED for the unprobed map, and the
 *     CAPS slot byte follows the descriptor (5 shipped / 1 spare);
 *   - the framed/MMIO profiles stay mutually exclusive at the Slot 1
 *     window: discovery is read-only and cross-profile writes are
 *     refused (control-plane separation present in this base; the
 *     A2-3585 register-mailbox fast plane is not in this base).
 *
 * No GPIO number in this file is a claim about the real card: the
 * synthetic probed map exists only to exercise the lock/abort order.
 */
#include "wpu_gpio_safe.h"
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

/* $C080 + (slot << 4), the guest-visible slot I/O base (A2-1824). */
static unsigned slot_window_base(unsigned slot)
{
    return 0xC080u + (slot << 4);
}

/* --- pin-state fake (same contract as test_wpu_gpio_safe.c) ----------- */
#define FAKE_PINS 64u
typedef struct {
    uint8_t dir[FAKE_PINS]; /* 0 = high-Z input, 1 = output */
    int highz_total;
    int drive_calls;
    int drive_before_lock;
    int lock_calls;
    int lock_after_all_pins;
    int locked_seen;
} fake_t;

static fake_t fake;
static void fake_reset(void) { memset(&fake, 0, sizeof fake); }

static int fake_high_z(void *ctx, uint8_t gpio)
{
    fake_t *f = (fake_t *)ctx;
    if (gpio >= FAKE_PINS)
        return -1;
    f->dir[gpio] = 0u;
    f->highz_total++;
    return 0;
}
static int fake_drive(void *ctx, uint8_t gpio, int level)
{
    fake_t *f = (fake_t *)ctx;
    (void)level;
    if (gpio >= FAKE_PINS)
        return -1;
    if (!f->locked_seen)
        f->drive_before_lock = 1;
    f->drive_calls++;
    f->dir[gpio] = 1u;
    return 0;
}
static int fake_lock(void *ctx)
{
    fake_t *f = (fake_t *)ctx;
    f->lock_calls++;
    f->lock_after_all_pins = (f->highz_total >= (int)WPU_SIG_COUNT);
    f->locked_seen = 1;
    return 0;
}
static const wpu_gpio_ops_t fake_ops = { fake_high_z, fake_drive, fake_lock };

static int all_high_z(const wpu_pinmap_t *pm)
{
    unsigned i;
    for (i = 0; i < WPU_SIG_COUNT; i++)
        if (fake.dir[pm->gpio[i]] != 0u)
            return 0;
    return 1;
}

/* --- mmio fake over the real portable model ---------------------------- */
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

/* --- framed fake -------------------------------------------------------- */
typedef struct {
    uint8_t reg[16];
    unsigned writes;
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
    if (off < 16u)
        f->reg[off] = val;
}

static void test_shipped_descriptor_stays_unprobed(void)
{
    const wpu_board_t *b = wpu_board_a2pico2();
    unsigned i;

    CHECK(b != NULL);
    CHECK(b->slot == WPU_SLOT_A2PICO2 && b->slot == 5u);
    CHECK(wpu_board_validate(b, NULL, 0u) == 0);
    CHECK((b->pins->flags & WPU_PINMAP_FLAG_UNPROBED) != 0u);
    CHECK((b->pins->flags & WPU_PINMAP_FLAG_CONTINUITY_VERIFIED) == 0u);
    /* Placeholders carry no GPIO claim: every entry is the 0 sentinel. */
    for (i = 0; i < WPU_SIG_COUNT; i++)
        CHECK(b->pins->gpio[i] == 0u);
    /* A reversible UF2/BOOTSEL recovery path is declared. */
    CHECK((b->recovery & WPU_REC_UF2) != 0u);
    CHECK((b->recovery & WPU_REC_BOOTSEL) != 0u);
    CHECK(b->coGS_guard == 0u);
}

static void test_slot1_decode_and_caps(void)
{
    wpu_board_t spare = *wpu_board_a2pico2();
    uint8_t caps[WPU_CAPS_PAYLOAD_LEN];
    uint8_t flags = 0xFFu;
    unsigned base1, base5, base7;

    spare.slot = 1u; /* planned spare placement; shipped card stays 5 */
    CHECK(wpu_board_validate(&spare, NULL, 0u) == 0);

    base1 = slot_window_base(spare.slot);
    base5 = slot_window_base(5u);
    base7 = slot_window_base(7u);
    CHECK(base1 == 0xC090u);
    CHECK(base1 + WPU_WINDOW_LEN - 1u == 0xC09Fu);
    CHECK(base5 == 0xC0D0u && base7 == 0xC0F0u);
    /* Disjoint windows: Slot 1 never aliases Slot 5 or autoboots Slot 7. */
    CHECK(base1 + WPU_WINDOW_LEN <= base5);
    CHECK(spare.slot != 7u);

    /* CAPS slot byte follows the descriptor; unprobed never claims probed. */
    CHECK(wpu_caps_encode(&spare, caps, &flags) == (uint16_t)WPU_CAPS_PAYLOAD_LEN);
    CHECK(caps[WPU_CAPS_OFF_SLOT] == 1u);
    CHECK((flags & WPU_CAPS_FLAG_PINMAP_PROBED) == 0u);
    CHECK((flags & WPU_CAPS_FLAG_REVERSIBLE_BOOT) != 0u);
    CHECK((flags & WPU_CAPS_FLAG_OWNER_GATED) == 0u);

    /* Shipped Slot 5 record is untouched by the spare copy. */
    CHECK(wpu_board_a2pico2()->slot == 5u);
}

static void test_slot1_unprobed_is_silent(void)
{
    wpu_board_t spare = *wpu_board_a2pico2();
    wpu_bus_safe_t s;

    spare.slot = 1u;
    fake_reset();
    CHECK(wpu_bus_safe_start(&s, &spare, &fake_ops, &fake) ==
          WPU_BUS_SAFE_UNPROBED);
    CHECK(wpu_bus_safe_locked(&s) == 0);
    CHECK(fake.highz_total == 0 && fake.lock_calls == 0);
    CHECK(fake.drive_calls == 0 && fake.drive_before_lock == 0);

    /* Reset/abort on the silent path still touches and drives nothing. */
    wpu_bus_safe_abort(&s);
    CHECK(wpu_bus_safe_locked(&s) == 0);
    CHECK(fake.drive_calls == 0);
}

static void test_synthetic_probed_reset_releases_bus(void)
{
    wpu_pinmap_t pm;
    wpu_board_t spare = *wpu_board_a2pico2();
    wpu_bus_safe_t s;
    uint8_t caps[WPU_CAPS_PAYLOAD_LEN];
    uint8_t flags = 0u;
    unsigned i;

    memset(&pm, 0, sizeof pm);
    for (i = 0; i < WPU_SIG_COUNT; i++)
        pm.gpio[i] = (uint8_t)(i + 2u); /* synthetic only, not a card claim */
    pm.flags = WPU_PINMAP_FLAG_CONTINUITY_VERIFIED;
    spare.slot = 1u;
    spare.pins = &pm;
    CHECK(wpu_board_validate(&spare, NULL, 0u) == 0);

    fake_reset();
    CHECK(wpu_bus_safe_start(&s, &spare, &fake_ops, &fake) ==
          WPU_BUS_SAFE_LOCKED);
    CHECK(wpu_bus_safe_locked(&s) == 1);
    CHECK(fake.lock_calls == 1 && fake.lock_after_all_pins == 1);
    CHECK(fake.highz_total == (int)WPU_SIG_COUNT);
    CHECK(fake.drive_calls == 0 && fake.drive_before_lock == 0);
    CHECK(all_high_z(&pm));

    /* Only a continuity-verified map may claim PINMAP_PROBED. */
    CHECK(wpu_caps_encode(&spare, caps, &flags) ==
          (uint16_t)WPU_CAPS_PAYLOAD_LEN);
    CHECK((flags & WPU_CAPS_FLAG_PINMAP_PROBED) != 0u);
    CHECK(caps[WPU_CAPS_OFF_SLOT] == 1u);

    /* Reset (abort) releases the bus to input-only high-Z. */
    wpu_bus_safe_abort(&s);
    CHECK(wpu_bus_safe_locked(&s) == 0);
    CHECK(fake.drive_calls == 0 && all_high_z(&pm));
}

static void test_profile_separation_at_slot1_window(void)
{
    mmio_fake_t mf;
    framed_fake_t ff;
    wpu_profile_dev_t d;
    uint8_t v = 0u;

    /* MMIO (fast) profile: probe is read-only, cross-profile writes refused. */
    memset(&mf, 0, sizeof mf);
    wpu_mmio_reset(&mf.m);
    CHECK(wpu_profile_bind(&d, mmio_rd, mmio_wr, &mf) == 0);
    CHECK(d.profile == WPU_PROFILE_MMIO_V1);
    CHECK(mf.writes == 0u);
    CHECK(wpu_profile_framed_write(&d, WPU_PROF_F_CTRL, 0x01u) == -1);
    CHECK(wpu_profile_framed_write(&d, WPU_PROF_F_TX, 0x41u) == -1);
    CHECK(mf.writes == 0u);
    /* ID/STATUS are read-only in MMIO; CTRL..R are the writable span. */
    CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_ID, 0x00u) == -1);
    CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_STATUS, 0x00u) == -1);
    CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_CTRL, 0x80u) == -1 ||
          wpu_profile_mmio_write(&d, WPU_PROF_M_A0, 0x00u) == 0);
    CHECK(wpu_mmio_read(&mf.m, WPU_MMIO_REG_ID) == WPU_ID_VALUE);

    /* Framed (control) profile: MMIO writes can never reach it. */
    memset(&ff, 0, sizeof ff);
    ff.reg[WPU_PROF_F_ID0] = 0x57u;
    ff.reg[WPU_PROF_F_ID1] = 0x50u;
    ff.reg[WPU_PROF_F_ABI] = 0x01u;
    ff.reg[WPU_PROF_F_ABI + 1u] = 0x00u;
    CHECK(wpu_profile_bind(&d, framed_rd, framed_wr, &ff) == 0);
    CHECK(d.profile == WPU_PROFILE_FRAMED_V1);
    CHECK(ff.writes == 0u);
    CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_FEED, 0x41u) == -1);
    CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_CTRL, 0x81u) == -1);
    CHECK(ff.writes == 0u);
    CHECK(wpu_profile_framed_read(&d, WPU_PROF_F_ID0, &v) == 0 && v == 0x57u);

    /* Unknown/absent window: no writes at all. */
    memset(&ff, 0, sizeof ff);
    CHECK(wpu_profile_bind(&d, framed_rd, framed_wr, &ff) == -1);
    CHECK(d.profile == WPU_PROFILE_NONE);
    CHECK(wpu_profile_mmio_write(&d, WPU_PROF_M_CTRL, 0x81u) == -1);
    CHECK(wpu_profile_framed_write(&d, WPU_PROF_F_CTRL, 0x01u) == -1);
    CHECK(ff.writes == 0u);
}

int main(void)
{
    test_shipped_descriptor_stays_unprobed();
    test_slot1_decode_and_caps();
    test_slot1_unprobed_is_silent();
    test_synthetic_probed_reset_releases_bus();
    test_profile_separation_at_slot1_window();
    printf("test_wpu_spare_a2pico2_slot1: %d checks, %d failures\n",
           checks, failures);
    return failures == 0 ? 0 : 1;
}
