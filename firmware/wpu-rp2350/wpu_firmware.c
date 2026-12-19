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
 * A2-1882: with -DWPU_GH20_PREDICT=1 the same slot path feeds the GH20
 * chain predictor port (`wpu_gh20_predict.h`):
 *   - every slot access is a passive bus record (`wpu_gh20_note_bus`);
 *   - a CTRL START write for the CRC32-family ops is a service
 *     submission (`wpu_gh20_note_submit`) whose role address is
 *     `$C0C0 + op` and whose concrete hash folds the A operands;
 *   - the first result-register read after a submission is the matching
 *     demand (`wpu_gh20_note_demand`), validated against the
 *     anticipation queue independent of confidence.
 * The window is a single-op model, so the predictor learns op-chain
 * transitions across submissions; the flag-OFF build is byte-identical
 * to the pre-A2-1882 recipe.
 *
 * The framed WPU protocol (existing firmware) is untouched: this
 * window is additive. Nothing here is flashed by automation; the
 * owner flashes RP2350 firmware by hand (firmware/README.md).
 */
#ifdef WPU_RP2350
#include "wpu_mmio.h"

static wpu_mmio_t wpu_window;

#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
#include "wpu_gh20_predict.h"

/*: slot-window base in the watched address space ($C080 + 4<<4). */
#define WPU_GH20_WINDOW_BASE 0xC0C0u

static wpu_gh20_t wpu_gh20;
static uint8_t wpu_gh20_op;
static uint16_t wpu_gh20_role;
static uint16_t wpu_gh20_hash;
static uint16_t wpu_gh20_size;
static uint8_t wpu_gh20_pending;

static uint16_t wpu_gh20_rd16(uint8_t lo, uint8_t hi)
{
    return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static void wpu_gh20_note_slot(unsigned offset, uint8_t val, int is_read)
{
    wpu_gh20_note_bus(&wpu_gh20,
                      (uint16_t)(WPU_GH20_WINDOW_BASE + offset), val,
                      is_read, 0);
}

static void wpu_gh20_note_ctrl_start(uint8_t val)
{
    uint8_t op = (uint8_t)(val & 0x07u);
    uint8_t a0 = wpu_mmio_read(&wpu_window, WPU_MMIO_REG_A0);
    uint8_t a1 = wpu_mmio_read(&wpu_window, WPU_MMIO_REG_A0 + 1);
    uint8_t a2 = wpu_mmio_read(&wpu_window, WPU_MMIO_REG_A0 + 2);
    uint8_t a3 = wpu_mmio_read(&wpu_window, WPU_MMIO_REG_A0 + 3);
    if (op == WPU_OP_CRC32_INIT || op == WPU_OP_CRC_FINAL ||
        op == WPU_OP_CRC32_POSIX_INIT) {
        /* CRC32-family ops map onto the GH20 crc32 service (op code 1). */
        wpu_gh20_op = 1;
        wpu_gh20_role = (uint16_t)(WPU_GH20_WINDOW_BASE + op);
        wpu_gh20_hash = (uint16_t)(wpu_gh20_rd16(a0, a1) ^
                                   wpu_gh20_rd16(a2, a3));
        wpu_gh20_size = 1;   /* one byte per FEED; the chain hook */
        wpu_gh20_pending = 1;
        wpu_gh20_note_submit(&wpu_gh20, wpu_gh20_op, wpu_gh20_role,
                             wpu_gh20_hash, wpu_gh20_size, 0);
    }
}
#endif /* WPU_GH20_PREDICT */

void wpu_firmware_init(void)
{
    wpu_mmio_reset(&wpu_window);
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
    /* Cap-32 state (6952 B) + the port's caller-owned pool keep the
     * predictor well inside the RP2350 SRAM budget. */
    wpu_gh20_init(&wpu_gh20, 32, WP_EV_PINNED_LRU, WP_ADM_REFUSE);
    wpu_gh20_set_prime(&wpu_gh20, 0);
    wpu_gh20_pending = 0;
#endif
}

/* Bus glue called by the slot decode: offset 0..15 within $C0n0. */
uint8_t wpu_bus_read(unsigned offset)
{
    uint8_t val = wpu_mmio_read(&wpu_window, offset);
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
    wpu_gh20_note_slot(offset, val, 1);
    if (wpu_gh20_pending && offset == WPU_MMIO_REG_R0) {
        (void)wpu_gh20_note_demand(&wpu_gh20, wpu_gh20_op,
                                       wpu_gh20_role, wpu_gh20_hash,
                                       wpu_gh20_size, 0);
        wpu_gh20_pending = 0;
    }
#endif
    return val;
}

void wpu_bus_write(unsigned offset, uint8_t val)
{
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
    wpu_gh20_note_slot(offset, val, 0);
    if (offset == WPU_MMIO_REG_CTRL && (val & WPU_CTRL_START)) {
        wpu_gh20_note_ctrl_start(val);
    }
#endif
    wpu_mmio_write(&wpu_window, offset, val);
}
#endif
