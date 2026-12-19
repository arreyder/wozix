/* test_wpu_gpio_safe.c - A2-1900 bus-safe startup tests.
 *
 * Runs wpu_bus_safe_start()/abort() against a pin-state fake that models
 * every pad and fails the test on any premature bus drive:
 *   - a drive before the bus timing lock is an order violation;
 *   - the lock must come after every mapped pad is high-Z;
 *   - the placeholder cogs-open map must result in zero pad touches and no
 *     lock at all;
 *   - pad/lock failures must never lock and must leave every touched pad
 *     back in high-Z.
 */
#include "wpu_gpio_safe.h"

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

#define FAKE_PINS 64u

typedef struct {
    uint8_t dir[FAKE_PINS];   /* 0 = high-Z input, 1 = output */
    uint8_t level[FAKE_PINS]; /* last driven level */
    int highz_calls[FAKE_PINS];
    int highz_total;
    int drive_calls;       /* any call before lock is an order violation */
    int drive_before_lock; /* sticky: a drive was seen while unlocked */
    int lock_calls;
    int lock_after_all_pins; /* snapshot at lock time */
    int locked_seen;
    int fail_pin; /* pin whose high_z fails; -1 = none */
    int fail_lock;
} fake_t;

static fake_t fake;

static void fake_reset(void)
{
    memset(&fake, 0, sizeof fake);
    fake.fail_pin = -1;
}

static int fake_high_z(void *ctx, uint8_t gpio)
{
    fake_t *f = (fake_t *)ctx;

    if (gpio >= FAKE_PINS)
        return -1;
    if (f->fail_pin >= 0 && gpio == (uint8_t)f->fail_pin)
        return -1;
    f->dir[gpio] = 0u;
    f->level[gpio] = 0u;
    f->highz_calls[gpio]++;
    f->highz_total++;
    return 0;
}

static int fake_drive(void *ctx, uint8_t gpio, int level)
{
    fake_t *f = (fake_t *)ctx;

    if (gpio >= FAKE_PINS)
        return -1;
    if (!f->locked_seen)
        f->drive_before_lock = 1; /* the startup sequence must never do this */
    f->drive_calls++;
    f->dir[gpio] = 1u;
    f->level[gpio] = (uint8_t)(level != 0);
    return 0;
}

static int fake_lock(void *ctx)
{
    fake_t *f = (fake_t *)ctx;

    f->lock_calls++;
    f->lock_after_all_pins = (f->highz_total >= (int)WPU_SIG_COUNT);
    if (f->fail_lock)
        return -1;
    f->locked_seen = 1;
    return 0;
}

static const wpu_gpio_ops_t fake_ops = {
    fake_high_z, fake_drive, fake_lock
};

/* Synthetic probed map: every logical signal on its own plausible pad. */
static void make_probed(wpu_pinmap_t *pm)
{
    unsigned i;

    memset(pm, 0, sizeof *pm);
    for (i = 0; i < WPU_SIG_COUNT; i++)
        pm->gpio[i] = (uint8_t)(i + 2u);
    pm->flags = WPU_PINMAP_FLAG_CONTINUITY_VERIFIED;
}

static int all_pins_high_z(const wpu_pinmap_t *pm)
{
    unsigned i;

    for (i = 0; i < WPU_SIG_COUNT; i++)
        if (fake.dir[pm->gpio[i]] != 0u)
            return 0;
    return 1;
}

static void test_probed_locks_cleanly(void)
{
    wpu_pinmap_t pm;
    wpu_board_t b = *wpu_board_a2pico2();
    wpu_bus_safe_t s;

    make_probed(&pm);
    b.pins = &pm;
    fake_reset();

    CHECK(wpu_bus_safe_start(&s, &b, &fake_ops, &fake) == WPU_BUS_SAFE_LOCKED);
    CHECK(wpu_bus_safe_locked(&s) == 1);
    CHECK(fake.lock_calls == 1);
    CHECK(fake.lock_after_all_pins == 1);
    CHECK(fake.highz_total == (int)WPU_SIG_COUNT);
    CHECK(fake.drive_calls == 0 && fake.drive_before_lock == 0);
    CHECK(all_pins_high_z(&pm));
    CHECK(s.board == &b && s.ops == &fake_ops);
}

static void test_placeholder_stays_silent(void)
{
    const wpu_board_t *b = wpu_board_cogs_open();
    wpu_bus_safe_t s;

    fake_reset();
    CHECK(wpu_bus_safe_start(&s, b, &fake_ops, &fake) == WPU_BUS_SAFE_UNPROBED);
    CHECK(wpu_bus_safe_locked(&s) == 0);
    CHECK(fake.highz_total == 0 && fake.lock_calls == 0 && fake.drive_calls == 0);

    /* the placeholder descriptor itself still validates (it is shipped) */
    CHECK(wpu_board_validate(b, NULL, 0u) == 0);
    CHECK((b->pins->flags & WPU_PINMAP_FLAG_UNPROBED) != 0u);
    CHECK((b->pins->flags & WPU_PINMAP_FLAG_CONTINUITY_VERIFIED) == 0u);
}

static void test_bad_descriptor_touches_nothing(void)
{
    wpu_pinmap_t pm;
    wpu_board_t b = *wpu_board_a2pico2();
    wpu_bus_safe_t s;

    make_probed(&pm);
    b.pins = &pm;
    fake_reset();

    b.slot = 0u; /* invalid */
    CHECK(wpu_bus_safe_start(&s, &b, &fake_ops, &fake) ==
          WPU_BUS_SAFE_BAD_DESCRIPTOR);
    CHECK(wpu_bus_safe_locked(&s) == 0);
    CHECK(fake.highz_total == 0 && fake.lock_calls == 0 && fake.drive_calls == 0);

    fake_reset();
    CHECK(wpu_bus_safe_start(&s, NULL, &fake_ops, &fake) ==
          WPU_BUS_SAFE_BAD_DESCRIPTOR);
    CHECK(wpu_bus_safe_start(&s, wpu_board_a2pico2(), NULL, &fake) ==
          WPU_BUS_SAFE_BAD_DESCRIPTOR);
    CHECK(wpu_bus_safe_start(NULL, wpu_board_a2pico2(), &fake_ops, &fake) ==
          WPU_BUS_SAFE_BAD_DESCRIPTOR);
    CHECK(fake.highz_total == 0 && fake.lock_calls == 0);

    /* a map that cleared UNPROBED without the continuity marker is rejected
     * by descriptor validation: no lock */
    make_probed(&pm);
    pm.flags = 0u;
    b = *wpu_board_a2pico2();
    b.pins = &pm;
    fake_reset();
    CHECK(wpu_bus_safe_start(&s, &b, &fake_ops, &fake) ==
          WPU_BUS_SAFE_BAD_DESCRIPTOR);
    CHECK(fake.lock_calls == 0 && fake.drive_calls == 0);
}

static void test_abort_returns_high_z(void)
{
    wpu_pinmap_t pm;
    wpu_board_t b = *wpu_board_a2pico2();
    wpu_bus_safe_t s;

    make_probed(&pm);
    b.pins = &pm;
    fake_reset();

    CHECK(wpu_bus_safe_start(&s, &b, &fake_ops, &fake) == WPU_BUS_SAFE_LOCKED);
    wpu_bus_safe_abort(&s);
    CHECK(wpu_bus_safe_locked(&s) == 0);
    CHECK(fake.highz_total == 2 * (int)WPU_SIG_COUNT);
    CHECK(fake.drive_calls == 0 && all_pins_high_z(&pm));

    /* re-init after abort locks again, still with zero drive */
    CHECK(wpu_bus_safe_start(&s, &b, &fake_ops, &fake) == WPU_BUS_SAFE_LOCKED);
    CHECK(fake.lock_calls == 2 && fake.drive_calls == 0);

    /* abort on a never-started context is harmless */
    memset(&s, 0, sizeof s);
    wpu_bus_safe_abort(&s);
    wpu_bus_safe_abort(NULL);
}

static void test_pad_and_lock_failures(void)
{
    wpu_pinmap_t pm;
    wpu_board_t b = *wpu_board_a2pico2();
    wpu_bus_safe_t s;

    make_probed(&pm);
    b.pins = &pm;

    /* one pad refuses high-Z: no lock, nothing left driving */
    fake_reset();
    fake.fail_pin = (int)pm.gpio[3];
    CHECK(wpu_bus_safe_start(&s, &b, &fake_ops, &fake) ==
          WPU_BUS_SAFE_PIN_FAILED);
    CHECK(wpu_bus_safe_locked(&s) == 0);
    CHECK(fake.lock_calls == 0 && fake.drive_calls == 0);
    CHECK(fake.highz_total >= (int)WPU_SIG_COUNT);

    /* timing lock refuses: pins are re-set high-Z and the context is closed */
    fake_reset();
    fake.fail_lock = 1;
    CHECK(wpu_bus_safe_start(&s, &b, &fake_ops, &fake) ==
          WPU_BUS_SAFE_LOCK_FAILED);
    CHECK(wpu_bus_safe_locked(&s) == 0);
    CHECK(fake.lock_calls == 1 && fake.drive_calls == 0);
    CHECK(fake.highz_total == 2 * (int)WPU_SIG_COUNT);

    /* ops without the required entries are rejected before any call */
    fake_reset();
    {
        wpu_gpio_ops_t bad = fake_ops;

        bad.pin_high_z = NULL;
        CHECK(wpu_bus_safe_start(&s, &b, &bad, &fake) ==
              WPU_BUS_SAFE_BAD_DESCRIPTOR);
        bad = fake_ops;
        bad.bus_timing_lock = NULL;
        CHECK(wpu_bus_safe_start(&s, &b, &bad, &fake) ==
              WPU_BUS_SAFE_BAD_DESCRIPTOR);
        CHECK(fake.highz_total == 0 && fake.lock_calls == 0);
    }
}

int main(void)
{
    test_probed_locks_cleanly();
    test_placeholder_stays_silent();
    test_bad_descriptor_touches_nothing();
    test_abort_returns_high_z();
    test_pad_and_lock_failures();
    printf("test_wpu_gpio_safe: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
