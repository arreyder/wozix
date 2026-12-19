/* wpu_gpio_safe.h - reset-to-bus-safe GPIO discipline (A2-1900).
 *
 * The clean-slate open CoGS spec (docs/architecture/cogs-open-wpu-target.md
 * section 3) requires, before the Apple II bus timing lock:
 *
 *   - every GPIO high-impedance (no output enables, no pulls fighting //e
 *     lines), and
 *   - no //e-visible register responding until the board descriptor
 *     validates; an invalid or placeholder descriptor leaves the target in
 *     silent high-Z, never half-decoded.
 *
 * `wpu_bus_safe_start()` is that sequence.  It is hardware-independent: the
 * caller supplies a `wpu_gpio_ops_t` vtable, so production firmware binds it
 * to the RP2350 pads while host tests bind it to a pin-state fake that fails
 * the test on any premature drive.  The sequence itself never calls
 * `pin_drive`; a boot that drives the bus before lock is a failed boot, not
 * a degraded one (spec section 3).
 *
 * Placeholder maps (`WPU_PINMAP_FLAG_UNPROBED`) take the silent path: no
 * pin is touched (their GPIO entries are unknown), the bus lock is never
 * asserted, and `wpu_bus_safe_locked()` stays 0.
 *
 * Abort path: `wpu_bus_safe_abort()` returns every mapped pin to high-Z
 * before any re-initialization writes (watchdog/reset during a bus
 * transaction, spec section 3).
 */
#ifndef WPU_GPIO_SAFE_H
#define WPU_GPIO_SAFE_H

#include <stdint.h>

#include "wpu_bsp.h"

/* Hardware seam.  `pin_high_z` must leave the pad a floating input (driver
 * off, pulls off, input path on) and must not drive the pin; `pin_drive` is
 * only ever legal after the bus timing lock (the startup sequence never
 * calls it); `bus_timing_lock` is called exactly once, after every mapped
 * pin is high-Z, and returns 0 when the timing relationship is locked. */
typedef struct {
    int (*pin_high_z)(void *ctx, uint8_t gpio);
    int (*pin_drive)(void *ctx, uint8_t gpio, int level);
    int (*bus_timing_lock)(void *ctx);
} wpu_gpio_ops_t;

typedef enum {
    WPU_BUS_SAFE_LOCKED = 0,        /* every pin high-Z, timing locked */
    WPU_BUS_SAFE_UNPROBED = 1,      /* placeholder map: silent, never locks */
    WPU_BUS_SAFE_BAD_DESCRIPTOR = 2,/* nothing touched, no lock */
    WPU_BUS_SAFE_PIN_FAILED = 3,    /* a pad refused high-Z; no lock */
    WPU_BUS_SAFE_LOCK_FAILED = 4    /* timing lock refused; no lock */
} wpu_bus_safe_result_t;

typedef struct {
    const wpu_board_t *board;
    const wpu_gpio_ops_t *ops;
    void *ctx;
    uint8_t locked;
    uint8_t pins_configured;
} wpu_bus_safe_t;

/* Run the bus-safe sequence.  Returns WPU_BUS_SAFE_LOCKED when the target
 * may proceed to bus decode, WPU_BUS_SAFE_UNPROBED for a placeholder map
 * (stay silent), or a failure result.  Never drives a pin. */
wpu_bus_safe_result_t wpu_bus_safe_start(wpu_bus_safe_t *s,
                                         const wpu_board_t *b,
                                         const wpu_gpio_ops_t *ops,
                                         void *ctx);

/* Return every mapped pin to high-Z before re-initialization.  Safe to
 * call on an unstarted/failed context; never drives a pin. */
void wpu_bus_safe_abort(wpu_bus_safe_t *s);

/* 1 when the bus timing relationship is locked (bus decode may run). */
int wpu_bus_safe_locked(const wpu_bus_safe_t *s);

#endif /* WPU_GPIO_SAFE_H */
