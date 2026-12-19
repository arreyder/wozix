/* wpu_gpio_safe.c - reset-to-bus-safe GPIO discipline (A2-1900).
 *
 * Sequence (spec section 3), in this exact order:
 *   1. reject a NULL/invalid context: nothing touched, no lock;
 *   2. reject an invalid descriptor: nothing touched, no lock;
 *   3. placeholder map (UNPROBED): touch nothing, never lock -- the target
 *      stays silent until the continuity record replaces the map;
 *   4. probed map: every mapped signal to high-Z, then exactly one bus
 *      timing lock.  Any pad failure aborts before the lock; a lock
 *      failure leaves the pins high-Z.
 * `pin_drive` is never called here.
 */
#include "wpu_gpio_safe.h"

static int map_usable(const wpu_pinmap_t *pm)
{
    return (pm->flags & WPU_PINMAP_FLAG_UNPROBED) == 0u &&
           (pm->flags & WPU_PINMAP_FLAG_CONTINUITY_VERIFIED) != 0u;
}

wpu_bus_safe_result_t wpu_bus_safe_start(wpu_bus_safe_t *s,
                                         const wpu_board_t *b,
                                         const wpu_gpio_ops_t *ops,
                                         void *ctx)
{
    unsigned i;

    if (s == NULL || b == NULL || ops == NULL || ops->pin_high_z == NULL ||
        ops->bus_timing_lock == NULL)
        return WPU_BUS_SAFE_BAD_DESCRIPTOR;

    s->board = b;
    s->ops = ops;
    s->ctx = ctx;
    s->locked = 0u;
    s->pins_configured = 0u;

    if (wpu_board_validate(b, NULL, 0u) != 0)
        return WPU_BUS_SAFE_BAD_DESCRIPTOR;

    if (!map_usable(b->pins))
        return WPU_BUS_SAFE_UNPROBED;

    for (i = 0; i < WPU_SIG_COUNT; i++) {
        s->pins_configured = 1u; /* abort covers pins already touched */
        if (ops->pin_high_z(ctx, b->pins->gpio[i]) != 0) {
            wpu_bus_safe_abort(s);
            return WPU_BUS_SAFE_PIN_FAILED;
        }
    }

    if (ops->bus_timing_lock(ctx) != 0) {
        wpu_bus_safe_abort(s);
        return WPU_BUS_SAFE_LOCK_FAILED;
    }

    s->locked = 1u;
    return WPU_BUS_SAFE_LOCKED;
}

void wpu_bus_safe_abort(wpu_bus_safe_t *s)
{
    unsigned i;

    if (s == NULL)
        return;

    s->locked = 0u;
    if (s->pins_configured != 0u && s->board != NULL && s->ops != NULL &&
        s->ops->pin_high_z != NULL && map_usable(s->board->pins)) {
        for (i = 0; i < WPU_SIG_COUNT; i++)
            (void)s->ops->pin_high_z(s->ctx, s->board->pins->gpio[i]);
    }
    s->pins_configured = 0u;
}

int wpu_bus_safe_locked(const wpu_bus_safe_t *s)
{
    return s != NULL && s->locked != 0u;
}
