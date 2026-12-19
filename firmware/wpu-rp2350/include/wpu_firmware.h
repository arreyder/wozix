/* A2-1888: platform bus-glue declarations for wpu_firmware.c.
 *
 * The slot decode calls wpu_bus_read/wpu_bus_write with the offset
 * within its 16-byte $C0n0 window (and, when cycle counts are known,
 * the cycle delta).  With -DWPU_GH20_PREDICT=1 the same file exposes
 * the GH20 predictor tap entries:
 *   - wpu_gh20_watch: one watched-window ($C000-$C0FF) passive bus
 *     cycle for the predictor decode;
 *   - wpu_gh20_slot_ctx: the static predictor context, so a host
 *     harness can re-init per capture configuration and read the
 *     decision counters after flush.
 */
#ifndef WPU_FIRMWARE_H
#define WPU_FIRMWARE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void wpu_firmware_init(void);

/* offset 0..15 within $C0n0; delta = bus cycles, 0 when not measured. */
uint8_t wpu_bus_read(unsigned offset, unsigned delta);
void wpu_bus_write(unsigned offset, uint8_t val, unsigned delta);

#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
#include "wpu_gh20_predict.h"

/*: one watched-window bus cycle (addr in $C000-$C0FF). */
void wpu_gh20_watch(uint16_t addr, uint8_t data, int is_read, unsigned delta);
/*: the caller-owned static context behind the slot glue. */
wpu_gh20_t *wpu_gh20_slot_ctx(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* WPU_FIRMWARE_H */
