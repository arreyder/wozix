/* A2-1650: RP2350 (a2pico2-wpu) firmware glue for the $C0nX MMIO window.
 *
 * This translation unit is compiled ONLY for the target
 * (-DWPU_RP2350 with the Pico SDK); the HOST build compiles the
 * portable model (wpu_mmio.c) plus its tests and never links this
 * file. On target, the Apple II bus decode for slot n presents
 * $C0n0..$C0nF; each bus read/write is forwarded to wpu_mmio_read /
 * wpu_mmio_write, and the engines run at RP2350 speed behind the
 * STATUS.READY poll (the model is synchronous, so READY is always
 * set by the time CTRL returns -- the poll remains correct, and a
 * future async engine sets READY on completion).
 *
 * The framed WPU protocol (existing firmware) is untouched: this
 * window is additive. Nothing here is flashed by automation; the
 * owner flashes RP2350 firmware by hand (firmware/README.md).
 */
#ifdef WPU_RP2350
#include "wpu_mmio.h"

static wpu_mmio_t wpu_window;

void wpu_firmware_init(void) { wpu_mmio_reset(&wpu_window); }

/* Bus glue called by the slot decode: offset 0..15 within $C0n0. */
uint8_t wpu_bus_read(unsigned offset)  { return wpu_mmio_read(&wpu_window, offset); }
void    wpu_bus_write(unsigned offset, uint8_t val) { wpu_mmio_write(&wpu_window, offset, val); }
#endif
