/* A2-1650: RP2350 (a2pico2-wpu) firmware glue for the $C0nX MMIO window.
 *
 * This translation unit is compiled ONLY for the target
 * (-DWPU_RP2350 with the Pico SDK); the HOST build compiles the
 * portable model (wpu_mmio.c) plus its tests and otherwise never links
 * this file. On target, the Apple II bus decode for slot n presents
 * $C0n0..$C0nF; each bus read/write is forwarded to wpu_mmio_read /
 * wpu_mmio_write, and the engines run at RP2350 speed behind the
 * STATUS.READY poll (the model is synchronous, so READY is always
 * set by the time CTRL returns -- the poll remains correct, and a
 * future async engine sets READY on completion).
 *
 * A2-1882/A2-1888: with -DWPU_GH20_PREDICT=1 the slot path also feeds
 * the GH20 chain predictor port (`wpu_gh20_predict.h`).  The predictor
 * observes the A2-1876 bus-only capture protocol -- the same bytes the
 * held-out `.a2tr` corpus carries and the Python reference decodes:
 *   - a 7-byte descriptor write burst at $C0C0-$C0C6
 *     (op, role_lo, role_hi, hash_lo, hash_hi, size_lo, size_hi)
 *     is a service submission (`wpu_gh20_note_submit`) for op 1..3 with
 *     a non-zero role;
 *   - the matching 7-byte readback read burst at $C0C8-$C0CE is the
 *     demand (`wpu_gh20_note_demand`), validated against the
 *     anticipation queue independent of confidence;
 *   - every other cycle in the watched $C000-$C0FF window is a passive
 *     bus record (`wpu_gh20_note_bus`).
 * The platform bus entries (`wpu_bus_read`/`wpu_bus_write`, offsets
 * within the 16-byte slot window) decode their own window and keep
 * serving the MMIO model; `wpu_gh20_watch` is the tap entry for the
 * rest of the watched window (used by the A2-1888 host replay harness,
 * which drives the same decode).  The flag-OFF build is byte-identical
 * to the pre-A2-1888 recipe.
 *
 * The framed WPU protocol (existing firmware) is untouched: this
 * window is additive. Nothing here is flashed by automation; the
 * owner flashes RP2350 firmware by hand (firmware/README.md).
 */
#ifdef WPU_RP2350
#include "wpu_firmware.h"
#include "wpu_mmio.h"

static wpu_mmio_t wpu_window;

#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
#include "wpu_gh20_predict.h"

/* A2-1890: the target sizes the core tables for this context, so the
 * inits and the interned a2tr symbol families must fit at compile time. */
#if WP_STR_LEN < 15
#error "WPU GH20 slot glue needs WP_STR_LEN >= 15 (a2tr-addr: + 4 hex)"
#endif
#if WP_MAX_CAPACITY < 32
#error "WPU GH20 slot glue inits the predictor at capacity 32"
#endif

/*: watched passive-bus window (matches the A2-1876 capture window). */
#define WPU_GH20_WINDOW_LO 0xC000u
#define WPU_GH20_WINDOW_HI 0xC0FFu
/*: capture-protocol descriptor (write) and readback (read) ranges. */
#define WPU_GH20_DESC_LO 0xC0C0u
#define WPU_GH20_DESC_HI 0xC0C6u
#define WPU_GH20_RB_LO 0xC0C8u
#define WPU_GH20_RB_HI 0xC0CEu
/*: slot-window base for the platform bus entries. */
#define WPU_GH20_SLOT_BASE 0xC0C0u

static wpu_gh20_t wpu_gh20;
static uint8_t wpu_gh20_desc[7];
static uint8_t wpu_gh20_rb[7];
static unsigned wpu_gh20_ndesc;
static unsigned wpu_gh20_nrb;
static unsigned wpu_gh20_desc_cycles;
static unsigned wpu_gh20_rb_cycles;

/*: op codes shared with the capture protocol (1 crc32, 2 sha256, 3 copy). */
static const uint8_t wpu_gh20_op_svc[4] = {0, WPU_GH20_OP_CRC32,
                                           WPU_GH20_OP_SHA256,
                                           WPU_GH20_OP_COPY};

static uint16_t wpu_gh20_rd16(uint8_t lo, uint8_t hi)
{
    return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

/*: one watched-window cycle: decode the capture protocol into port
 * events.  Unknown/out-of-window cycles are ignored (the tap filters
 * them in the A2-1888 harness exactly like the reference reader). */
static void wpu_gh20_cycle(uint16_t addr, uint8_t data, int is_read,
                           unsigned delta)
{
    if (addr < WPU_GH20_WINDOW_LO || addr > WPU_GH20_WINDOW_HI) {
        return;
    }
    if (!is_read && addr >= WPU_GH20_DESC_LO && addr <= WPU_GH20_DESC_HI) {
        wpu_gh20_desc[wpu_gh20_ndesc++] = data;
        wpu_gh20_desc_cycles += delta;
        if (wpu_gh20_ndesc == 7u) {
            uint8_t op = wpu_gh20_desc[0];
            uint16_t role = wpu_gh20_rd16(wpu_gh20_desc[1],
                                          wpu_gh20_desc[2]);
            uint16_t hash = wpu_gh20_rd16(wpu_gh20_desc[3],
                                          wpu_gh20_desc[4]);
            uint16_t size = wpu_gh20_rd16(wpu_gh20_desc[5],
                                          wpu_gh20_desc[6]);
            if (op >= 1u && op <= 3u && role != 0u) {
                wpu_gh20_note_submit(&wpu_gh20, wpu_gh20_op_svc[op], role,
                                     hash, size, wpu_gh20_desc_cycles);
            }
            wpu_gh20_ndesc = 0u;
            wpu_gh20_desc_cycles = 0u;
        }
        return;
    }
    if (is_read && addr >= WPU_GH20_RB_LO && addr <= WPU_GH20_RB_HI) {
        wpu_gh20_rb[wpu_gh20_nrb++] = data;
        wpu_gh20_rb_cycles += delta;
        if (wpu_gh20_nrb == 7u) {
            uint8_t op = wpu_gh20_rb[0];
            uint16_t role = wpu_gh20_rd16(wpu_gh20_rb[1], wpu_gh20_rb[2]);
            uint16_t hash = wpu_gh20_rd16(wpu_gh20_rb[3], wpu_gh20_rb[4]);
            uint16_t size = wpu_gh20_rd16(wpu_gh20_rb[5], wpu_gh20_rb[6]);
            if (op >= 1u && op <= 3u && role != 0u) {
                (void)wpu_gh20_note_demand(&wpu_gh20, wpu_gh20_op_svc[op],
                                           role, hash, size,
                                           wpu_gh20_rb_cycles);
            }
            wpu_gh20_nrb = 0u;
            wpu_gh20_rb_cycles = 0u;
        }
        return;
    }
    wpu_gh20_note_bus(&wpu_gh20, addr, data, is_read, delta);
}

void wpu_gh20_watch(uint16_t addr, uint8_t data, int is_read, unsigned delta)
{
    wpu_gh20_cycle(addr, data, is_read, delta);
}

wpu_gh20_t *wpu_gh20_slot_ctx(void)
{
    return &wpu_gh20;
}
#endif /* WPU_GH20_PREDICT */

void wpu_firmware_init(void)
{
    wpu_mmio_reset(&wpu_window);
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
    /* Cap-32 state (6952 B) + the port's caller-owned pool keep the
     * predictor well inside the RP2350 SRAM budget; the A2-1888 replay
     * harness re-inits the same context per capture configuration. */
    wpu_gh20_init(&wpu_gh20, 32, WP_EV_PINNED_LRU, WP_ADM_REFUSE);
    wpu_gh20_set_prime(&wpu_gh20, 0);
    wpu_gh20_ndesc = 0u;
    wpu_gh20_nrb = 0u;
    wpu_gh20_desc_cycles = 0u;
    wpu_gh20_rb_cycles = 0u;
#endif
}

/* Bus glue called by the slot decode: offset 0..15 within $C0n0. */
uint8_t wpu_bus_read(unsigned offset, unsigned delta)
{
    uint8_t val;
    offset &= 0x0Fu;
    val = wpu_mmio_read(&wpu_window, offset);
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
    wpu_gh20_cycle((uint16_t)(WPU_GH20_SLOT_BASE + offset), val, 1, delta);
#else
    (void)delta; /* A2-1894: the cycle delta is only consumed by the predictor;
                  * GCC -Werror=unused-parameter under `make crosscheck` */
#endif
    return val;
}

void wpu_bus_write(unsigned offset, uint8_t val, unsigned delta)
{
    offset &= 0x0Fu;
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT
    wpu_gh20_cycle((uint16_t)(WPU_GH20_SLOT_BASE + offset), val, 0, delta);
#else
    (void)delta; /* A2-1894: see wpu_bus_read */
#endif
    wpu_mmio_write(&wpu_window, offset, val);
}
#endif
