/* main_a2pico2_slot1.c - standard A2Pico2 Slot-1 WPU firmware entry.
 *
 * Runs on the vendored upstream MIT oliverschmidt/a2pico @
 * 3dde515a6b8d49f6dbe7855406b2f3e635e40a98 core (pico/vendor/a2pico:
 * a2pico.h, a2pico2.c, a2pico2.pio, unmodified).  Upstream a2pico_init()
 * owns the 200 MHz clock, PIO0 addr/read/write state machines, pad setup
 * (GPIO 2..22 PIO0, hysteresis off, 12 mA), GPIO_RESET both-edge release
 * and re-arm, and the Core-1 launch.  The firmware builds on that:
 *
 *   - Bus-safe continuity gate BEFORE a2pico_init(): wpu_bus_safe_start()
 *     validates the active board descriptor.  In the default UNPROBED
 *     build (pico-slot1) it returns WPU_BUS_SAFE_UNPROBED and touches
 *     nothing, so a2pico_init() is NEVER called: PIO/GPIOs stay untouched
 *     and the card is 100% bus-silent (LED off, "armed=0 locked=0").
 *     In the opt-in armed build (pico-slot1-armed) the CONTINUITY_VERIFIED
 *     descriptor locks, then a2pico_resethandler(wpu_reset_handler) and
 *     a2pico_init(wpu_slot1_board) run.
 *
 *   - Core 1 (__time_critical_func(wpu_slot1_board)) NEVER calls
 *     fast_poll() and never masks interrupts on the read hot path.  It
 *     serves Slot-1 DEVSEL $C090-$C09F reads from a double-buffered
 *     16-byte register shadow bank:
 *         epoch = atomic_load(g_epoch);    // immediately before rxf read
 *         pico  = pio0->rxf[SM_ADDR];      // host fake: a2pico_getaddr()
 *         sh    = atomic_load(g_active_shadow);
 *         reply = (reg == FIFO) ? g_fifo_next : sh[reg];
 *         // stale-reply guard: epoch unchanged, ENBL low, SM_ADDR empty
 *         a2pico_putdata(reply);          <-- <= 20 ARM instructions
 *     Non-$C09x reads (IOSEL/IOSTROBE) never call a2pico_putdata() in the
 *     default and armed builds.  The opt-in -DWPU_A2PICO2_SLOT1_EXEC_ROM=1
 *     build (gh#50 / A2-3798) additionally serves the bounded 7-byte
 *     template at $C180-$C186 on read cycles through the cold path,
 *     using the immutable-snapshot/pin-through-RTS state machine in
 *     wpu_a2pico2_slot1_rom.c; all other IOSEL addresses and every write
 *     still leave D0..D7 released.  Write cycles read the delayed write-SM
 *     byte with a bounded epoch-checked wait, call
 *     wpu_a2pico2_slot1_fast_write(), and publish an updated inactive
 *     shadow bank under a short lock.  Core 0 prepares the inactive bank
 *     on completion publication (STATUS=DONE, RESULT, OUT_LEN, out_buf)
 *     and swaps g_active_shadow with one atomic store, respecting g_epoch
 *     / reset-abort so an aborted job never publishes a stale digest.
 *
 *   - Post-txf self-sample (zero latency added to the reply): after
 *     a2pico_putdata() the Core-1 loop executes 10 NOPs (~50 ns at
 *     200 MHz), reads sio_hw->gpio_in once, records g_last_raw /
 *     g_last_sample and advances the 4-stage GPIO 28 LED diagnostic:
 *       0 armed, no ENBL cycle yet (solid ON)
 *       1 ENBL cycles seen, no DEVSEL read yet
 *       2 late reply (ENBL already high at self-sample)
 *       3 ENBL low, D0..D7 mismatch
 *       4 ENBL low, D0..D7 matched the reply byte (clean pad drive)
 *     FIFO read cursor advancement (g_out_pos / g_fifo_next) runs AFTER
 *     a2pico_putdata() and the self-sample.
 *
 *   - Core 0 runs the armed CRC32/SHA-256 worker, non-blocking 5 s USB CDC
 *     heartbeat, and the repeating GPIO 28 LED blink pattern (N blinks of
 *     200 ms ON / 200 ms OFF for stage N=1..4, then a 1,000 ms OFF pause);
 *     none of it is skipped while the worker is hashing.
 *
 *   - -DWPU_SELFTEST_BENCH=ON (make pico-slot1-selftest) compiles an
 *     unseated bench latency self-test that drives the bus inputs via
 *     RP2350 gpio_set_inover and measures the exact reply latency with
 *     pio0->dbg_padoe / DWT CYCCNT over USB CDC.  It is COMPILED OUT of
 *     pico-slot1 and pico-slot1-armed.
 *
 * NOT flashed by automation; owner flashing approval required.
 */
#include <stdint.h>
#include <stdio.h>

#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/busctrl.h"
#include "hardware/structs/sysinfo.h"
#include "hardware/structs/sio.h"

#include "a2pico.h"
#include "wpu_a2pico2_slot1.h"
#include "wpu_gpio_safe.h"
#include "wpu_a2pico2_slot1_fast.h"
#include "wpu_a2pico2_slot1_gfx.h"
#include "wpu_a2pico2_slot1_rom.h"

#ifndef WPU_A2PICO2_SLOT1_EXEC_ROM
#define WPU_A2PICO2_SLOT1_EXEC_ROM 0
#endif

/* Option A Activity LED (P2-HW-SLOT1-ACTIVITY-LED, gh#16): opt-in define.
 * When set, the onboard LED (GPIO 28) is driven solid ON while the WPU is
 * armed and has seen bus activity (ENBL cycles or a DEVSEL read), and OFF
 * otherwise.  This replaces the stage-blink diagnostic LED.  Default off
 * keeps the shipped stage-blink behavior unchanged. */
#ifndef WPU_SLOT1_ACTIVITY_LED
#define WPU_SLOT1_ACTIVITY_LED 0
#endif

#if PICO_RP2350A != 0
#error "wpu-rp2350-a2pico2-slot1 requires the RP2350B board header (pico/boards/a2pico2.h, PICO_RP2350A=0); the SDK pico2 board (RP2350A=1) must not be used"
#endif

#define WPU_SM_ADDR   0u
#define WPU_SM_READ   1u
#define WPU_SM_WRITE  2u
#define WPU_DATA_MASK (0xFFu << WPU_A2P2_GPIO_DATA)
#define WPU_WRITE_WAIT_MAX 1024u
#define WPU_S1F_WINDOW 0x0090u /* Slot-1 DEVSEL $C090-$C09F */
/* One masked compare selects Slot-1 DEVSEL read cycles for the hot path. */
#define WPU_S1F_READ_SEL_MASK (WPU_A2P2_RW_BIT | 0x0FF0u)
#define WPU_S1F_READ_SEL_VALUE (WPU_A2P2_RW_BIT | WPU_S1F_WINDOW)
/* IRQ_WRITE in vendored upstream a2pico2.pio (non-public .define). */
#define WPU_PIO_IRQ_WRITE 1u
#define WPU_PIO_FSTAT_RXEMPTY(sm) \
    (pio0->fstat & (1u << (PIO_FSTAT_RXEMPTY_LSB + (sm))))

static wpu_a2pico2_slot1_fast_t g_fast;
#if WPU_A2PICO2_SLOT1_EXEC_ROM
/* Opt-in gh#50 bounded $C180-$C186 template snapshot state. */
static wpu_a2pico2_slot1_rom_t g_rom;
/* Core-1-owned epoch shadow for g_rom: the reset IRQ handler must never
 * mutate g_rom (Core 1 reads/mutates it without locks); Core 1 compares
 * this against the atomic g_epoch and lazily resets g_rom itself. */
static uint32_t g_rom_epoch;
static uint8_t g_rom_epoch_valid;
static volatile uint32_t g_rom_rd;
#endif

static volatile uint32_t g_devsel_rd, g_devsel_wr, g_resets;
static volatile uint32_t g_enbl_cycles, g_dropped_late;
static volatile uint32_t g_diag_stage;
static volatile uint32_t g_last_raw, g_last_sample;
static volatile uint32_t g_sm_enabled;
static volatile uint8_t g_armed;
static wpu_bus_safe_t g_safe;

/* Core-1-owned FIFO drain cursor / next reply byte (advanced after the
 * reply and self-sample; published by Core 0 before the shadow swap). */
static volatile uint16_t g_out_pos;
/* Reset epoch and FIFO reply byte share one hot base pointer so the read
 * path keeps both in a single 32-bit register (no extra literal load). */
typedef struct {
    volatile uint32_t epoch;
    volatile uint32_t fifo_next;
} wpu_hot_shared_t;
static wpu_hot_shared_t g_hot_shared;
#define g_epoch (g_hot_shared.epoch)
#define g_fifo_next (g_hot_shared.fifo_next)

/* 16-byte double-buffered shadow register bank.
 *   g_shadow[0..1]: ping-pong publication banks prepared by Core 1 writes
 *                   and by Core 0 completion publication, swapped with one
 *                   atomic pointer store.
 *   g_shadow_idle:  pristine reset-idle view (ID0..CAPS, STATUS=0, ...),
 *                   never written after init; the reset ISR points
 *                   g_active_shadow here for immediate reset-idle reads.
 * Core 1's hot read path only loads g_active_shadow and indexes it. */
static uint8_t g_shadow[2][16];
static uint8_t g_shadow_idle[16];
static uint8_t *g_active_shadow;
static uint32_t g_shadow_lock;

/* Onboard LED (GPIO 28 on standard A2Pico2) + 5 s heartbeat state. */
static int g_led_gpio = (int)WPU_A2P2_GPIO_LED;
static int g_led_state;
static uint32_t g_last_heartbeat_ms;
static int g_heartbeat_printed;

/* --- shadow bank ------------------------------------------------------ */
static void wpu_shadow_init(void)
{
    unsigned i;

    for (i = 0; i < WPU_A2P2_WINDOW_LEN; i++) {
        g_shadow[0][i] = 0u;
        g_shadow[1][i] = 0u;
        g_shadow_idle[i] = 0u;
    }
    g_shadow_idle[WPU_S1F_REG_ID0] = WPU_S1F_ID0;
    g_shadow_idle[WPU_S1F_REG_ID1] = WPU_S1F_ID1;
    g_shadow_idle[WPU_S1F_REG_SLOT] = WPU_S1F_SLOT;
    g_shadow_idle[WPU_S1F_REG_CAPS] =
        wpu_a2pico2_slot1_fast_caps_for(&g_fast);
    __atomic_store_n(&g_active_shadow, g_shadow_idle, __ATOMIC_RELEASE);
}

static inline void wpu_shadow_lock(void)
{
    while (__atomic_exchange_n(&g_shadow_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        /* Core 0 / Core 1 critical sections are a handful of stores. */
    }
}

static inline void wpu_shadow_unlock(void)
{
    __atomic_store_n(&g_shadow_lock, 0u, __ATOMIC_RELEASE);
}

/* Inactive writable ping-pong bank (under g_shadow_lock). */
static uint8_t *wpu_shadow_inactive_locked(void)
{
    uint8_t *cur = __atomic_load_n(&g_active_shadow, __ATOMIC_RELAXED);

    if (cur == g_shadow[0])
        return g_shadow[1];
    return g_shadow[0];
}

/* A2-4112: FIFO byte source for drain position `pos`.  Dynamic-runtime
 * results (RT_EXEC/EXEC_END) are published by poll() into rt_out (up to
 * WPU_RT_MAX_OUTPUT_BYTES) with rt_out_active set; classic ops (SHA-256,
 * CRC-32, ...) use the 32-byte out_buf.  Draining out_buf for an rt result
 * returned stale/out-of-bounds bytes on real silicon (development hardware,
 * 2c99a6c7). Both sources are bounds-checked.  Ordering: Core 0 writes rt_out/out_buf
 * and rt_out_active before the release store of g_active_shadow; Core 1
 * acquires g_active_shadow before any drain, so the bytes are visible. */
static inline uint8_t wpu_out_byte(uint16_t pos)
{
    /* A2-4294: GFX output (GFX_INFO descriptor / FLUSH_HGR span wire)
     * lives in the static bridge buffer published by Core-0 poll(). */
    if (__atomic_load_n(&g_fast.gfx_out_active, __ATOMIC_RELAXED) != 0u) {
        const uint8_t *p = __atomic_load_n(&g_fast.gfx_out,
                                           __ATOMIC_RELAXED);
        uint16_t len = __atomic_load_n(&g_fast.gfx_out_len,
                                       __ATOMIC_RELAXED);
        return (p != NULL && pos < len)
                   ? __atomic_load_n(&p[pos], __ATOMIC_RELAXED)
                   : 0u;
    }
    if (__atomic_load_n(&g_fast.rt_out_active, __ATOMIC_RELAXED) != 0u)
        return pos < WPU_RT_MAX_OUTPUT_BYTES
                   ? __atomic_load_n(&g_fast.rt_out[pos], __ATOMIC_RELAXED)
                   : 0u;
    return pos < WPU_S1F_MAX_OUTPUT
               ? __atomic_load_n(&g_fast.out_buf[pos], __ATOMIC_RELAXED)
               : 0u;
}

static void wpu_shadow_fill_from_fast(uint8_t *dst,
                                      const wpu_a2pico2_slot1_fast_t *f)
{
    uint16_t out_len = f->rt_out_active ? f->rt_out_len : f->out_len;

    dst[WPU_S1F_REG_ID0] = WPU_S1F_ID0;
    dst[WPU_S1F_REG_ID1] = WPU_S1F_ID1;
    dst[WPU_S1F_REG_SLOT] = WPU_S1F_SLOT;
    dst[WPU_S1F_REG_CAPS] = wpu_a2pico2_slot1_fast_caps_for(f);
    dst[WPU_S1F_REG_STATUS] = f->status;
    dst[WPU_S1F_REG_CTRL] = f->last_ctrl;
    dst[WPU_S1F_REG_FIFO] = (uint8_t)__atomic_load_n(&g_fifo_next, __ATOMIC_RELAXED);
    dst[WPU_S1F_REG_OP] = f->op;
    dst[WPU_S1F_REG_LENLO] = (uint8_t)f->in_len;
    dst[WPU_S1F_REG_LENHI] = (uint8_t)(f->in_len >> 8);
    dst[0xAu] = (uint8_t)f->result;
    dst[0xBu] = (uint8_t)(f->result >> 8);
    dst[0xCu] = (uint8_t)(f->result >> 16);
    dst[0xDu] = (uint8_t)(f->result >> 24);
    dst[0xEu] = (uint8_t)out_len;
    dst[0xFu] = (uint8_t)(out_len >> 8);
}

static void wpu_shadow_sync_from_fast_locked(void)
{
    uint8_t *dst = wpu_shadow_inactive_locked();

    wpu_shadow_fill_from_fast(dst, &g_fast);
    __atomic_store_n(&g_active_shadow, dst, __ATOMIC_RELEASE);
}

/* --- LED diagnostic / heartbeat --------------------------------------- */
static void wpu_led_apply(int on)
{
    if (g_led_state != on) {
        gpio_put((uint)g_led_gpio, on != 0);
        g_led_state = on;
    }
}

/* Armed + stage 0: solid ON.  Armed + stage N (1..4): N clear blinks of
 * 200 ms ON / 200 ms OFF, then a 1,000 ms OFF pause.  Unarmed: OFF. */
static void wpu_led_tick(uint32_t now_ms)
{
    uint32_t stage;

#if WPU_SLOT1_ACTIVITY_LED
    /* Option A Activity LED: solid ON while armed and bus activity seen. */
    if (!g_armed) {
        wpu_led_apply(0);
        return;
    }
    if (g_enbl_cycles > 0u || g_devsel_rd > 0u) {
        wpu_led_apply(1);
        return;
    }
    wpu_led_apply(0);
    return;
#endif
    if (!g_armed) {
        wpu_led_apply(0);
        return;
    }
    stage = g_diag_stage;
    if (stage == 0u) {
        wpu_led_apply(1);
        return;
    }
    if (stage > 4u)
        stage = 4u;
    {
        uint32_t active = stage * 400u;
        uint32_t period = active + 1000u;
        uint32_t t = now_ms % period;
        int on = 0;

        if (t < active)
            on = ((t / 200u) & 1u) == 0u;
        wpu_led_apply(on);
    }
}

static void wpu_heartbeat_armed_tick(uint32_t now_ms)
{
    if (g_heartbeat_printed &&
        (uint32_t)(now_ms - g_last_heartbeat_ms) < 5000u)
        return;
    g_last_heartbeat_ms = now_ms;
    g_heartbeat_printed = 1;
    printf("slot1-wpu alive, armed=1 sm_enabled=%u locked=%u stage=%u devsel_rd=%lu devsel_wr=%lu resets=%lu enbl_cycles=%lu dropped_late=%lu last_raw=0x%06lx last_sample=0x%08lx\n",
           (unsigned)g_sm_enabled,
           (unsigned)wpu_bus_safe_locked(&g_safe),
           (unsigned)g_diag_stage,
           (unsigned long)g_devsel_rd,
           (unsigned long)g_devsel_wr,
           (unsigned long)g_resets,
           (unsigned long)g_enbl_cycles,
           (unsigned long)g_dropped_late,
           (unsigned long)g_last_raw,
           (unsigned long)g_last_sample);
#if WPU_A2PICO2_SLOT1_EXEC_ROM
    printf("slot1-wpu exec-rom, rom_rd=%lu reads=%lu enters=%lu returns=%lu gen=%lu pinned=%u pending=%u committed=%lu rejected=%lu\n",
           (unsigned long)g_rom_rd,
           (unsigned long)g_rom.reads,
           (unsigned long)g_rom.enters,
           (unsigned long)g_rom.returns,
           (unsigned long)wpu_a2pico2_slot1_rom_active_generation(&g_rom),
           (unsigned)wpu_a2pico2_slot1_rom_pinned(&g_rom),
           (unsigned)g_rom.pending_valid,
           (unsigned long)g_rom.publishes_committed,
           (unsigned long)g_rom.rejects);
#endif
}

static void wpu_heartbeat_unarmed_tick(uint32_t now_ms)
{
    if (g_heartbeat_printed &&
        (uint32_t)(now_ms - g_last_heartbeat_ms) < 5000u)
        return;
    g_last_heartbeat_ms = now_ms;
    g_heartbeat_printed = 1;
    printf("slot1-wpu alive, armed=0 locked=%u sm_enabled=%u enbl_cycles=%lu\n",
           (unsigned)wpu_bus_safe_locked(&g_safe),
           (unsigned)g_sm_enabled,
           (unsigned long)g_enbl_cycles);
}

static void wpu_led_init(void)
{
    int led = a2pico_led();

    if (led < 0)
        led = (int)WPU_A2P2_GPIO_LED;
    g_led_gpio = led;
    gpio_init((uint)g_led_gpio);
    gpio_put((uint)g_led_gpio, false);
    gpio_set_dir((uint)g_led_gpio, true);
    gpio_put((uint)g_led_gpio, false);
    g_led_state = 0;
}

/* --- reset handler (called from upstream a2_reset on Core 1) ---------- */
static void __time_critical_func(wpu_reset_handler)(bool asserted)
{
    g_armed = asserted ? 0u : 1u;
    g_sm_enabled = asserted ? 0u : 1u;
    (void)__atomic_add_fetch(&g_epoch, 1u, __ATOMIC_ACQ_REL);
    if (asserted) {
        g_resets++;
        wpu_a2pico2_slot1_fast_irq_abort(&g_fast);
#if WPU_A2PICO2_SLOT1_EXEC_ROM
        /* Do NOT reset g_rom/g_rom_rd here: this handler runs in reset
         * IRQ context on Core 1's interrupt path while Core 1's exec
         * read cycle concurrently owns g_rom.  The atomic g_epoch
         * increment above is the signal; the exec read cycle lazily
         * resets g_rom when g_rom_epoch != epoch. */
#endif
        g_diag_stage = 0u;
        /* Upstream a2_reset() does not clear IRQ_WRITE on fall; a
         * write cut by RESET leaves a stale sample request that would
         * skew the write FIFO pairing by one byte.  Clear it here on the
         * reset fall edge (SMs are disabled until the rise re-inits). */
        pio_interrupt_clear(pio0, WPU_PIO_IRQ_WRITE);
        /* Post-reset reads must immediately see the clean reset-idle
         * shadow (ID0='W', ID1='P', SLOT=1, CAPS=0x1F|RUNTIME, STATUS=0). */
        wpu_shadow_lock();
        __atomic_store_n(&g_out_pos, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_fifo_next, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_active_shadow, g_shadow_idle, __ATOMIC_RELEASE);
        wpu_shadow_unlock();
    }
}

/* --- bus-safe ops (hardware seam for wpu_bus_safe_start) ------------- */
static int wpu_pin_high_z(void *ctx, uint8_t gpio)
{
    (void)ctx;
    gpio_set_function(gpio, GPIO_FUNC_SIO);
    gpio_disable_pulls(gpio);
    gpio_set_input_enabled(gpio, true);
    gpio_set_dir(gpio, false);
    if (gpio >= WPU_A2P2_GPIO_DATA &&
        gpio < WPU_A2P2_GPIO_DATA + WPU_A2P2_DATA_COUNT)
        pio_sm_set_pindirs_with_mask(pio0, 0, 0, WPU_DATA_MASK);
    return 0;
}

static int wpu_pin_drive(void *ctx, uint8_t gpio, int level)
{
    (void)ctx;
    (void)gpio;
    (void)level;
    return -1; /* startup must never drive; a call here is a bug */
}

static int wpu_bus_timing_lock(void *ctx)
{
    (void)ctx;
    /* All mapped pins were driven high-Z first; a2pico_init() runs right
     * after this callback and sets up/arms the upstream PIO0 machines. */
    return 0;
}

static const wpu_gpio_ops_t wpu_gpio_ops = {
    wpu_pin_high_z, wpu_pin_drive, wpu_bus_timing_lock
};

/* --- Core 1 write cycle (cold path; bounded wait, epoch-checked) ------ */
static void __attribute__((noinline, cold)) wpu_slot1_write_cycle(uint32_t pico,
                                                                  uint32_t epoch)
{
    unsigned retry;
    uint32_t data;
    uint32_t irq_state;

    g_enbl_cycles++;
    if (g_diag_stage < 1u)
        g_diag_stage = 1u;
    if (__atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE) != epoch)
        return; /* reset cut this write before its delayed data arrived */
    retry = WPU_WRITE_WAIT_MAX;
    while (WPU_PIO_FSTAT_RXEMPTY(WPU_SM_WRITE) &&
           __atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE) == epoch &&
           retry-- != 0u) {
        tight_loop_contents();
    }
    if (__atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE) != epoch)
        return; /* reset cut this write short: drop it, keep pairing */
    if (WPU_PIO_FSTAT_RXEMPTY(WPU_SM_WRITE))
        return; /* bounded wait expired: never spin forever */
    data = pio0->rxf[WPU_SM_WRITE] & 0xFFu;
    if ((pico & 0x0FF0u) != WPU_S1F_WINDOW)
        return;

    g_devsel_wr++;
    irq_state = save_and_disable_interrupts();
    wpu_shadow_lock();
    wpu_a2pico2_slot1_fast_write(&g_fast, pico & 0x0Fu, (uint8_t)data);
    /* Never rewind a drained FIFO on an unrelated register write: only
     * an empty output (CLEAR/RESET/START/failure) resets the cursor.
     * Fresh completions rewind when the result is published below. */
    if (g_fast.out_len == 0u) {
        __atomic_store_n(&g_out_pos, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_fifo_next, 0u, __ATOMIC_RELAXED);
    }
    wpu_shadow_sync_from_fast_locked();
    wpu_shadow_unlock();
    restore_interrupts(irq_state);
}

static void __attribute__((noinline, cold)) wpu_slot1_nondevsel_read(void)
{
    /* IOSEL/IOSTROBE/other-slot read: NEVER call putdata. */
    g_enbl_cycles++;
    if (g_diag_stage < 1u)
        g_diag_stage = 1u;
}

#if WPU_A2PICO2_SLOT1_EXEC_ROM
/* Cold IOSEL path for the bounded executable template at $C180-$C186.
 * The DEVSEL read hot path above is untouched.  The reply uses the same
 * epoch/ENBL/RXEMPTY stale-reply guard before putdata. */
static void __attribute__((noinline, cold))
wpu_slot1_exec_read_cycle(uint32_t pico, uint32_t epoch)
{
    uint16_t addr = (uint16_t)(pico & 0x0FFFu);
    uint8_t reply;
    uint32_t irq_state;

    /* Lazy reset sync (g_rom is Core-1-owned): if a bus reset bumped
     * g_epoch since the last exec read, reset the ROM state here, on
     * Core 1, before touching it.  The reset IRQ handler itself never
     * mutates g_rom/g_rom_rd. */
    if (!g_rom_epoch_valid) {
        /* First exec read after rom_init: the ROM is already the fixed
         * baseline, so just adopt the current epoch (startup reset-edge
         * bumps from a2pico_init must not consume a generation). */
        g_rom_epoch = epoch;
        g_rom_epoch_valid = 1u;
    } else if (g_rom_epoch != epoch) {
        wpu_a2pico2_slot1_rom_reset(&g_rom);
        g_rom_rd = 0u;
        g_rom_epoch = epoch;
    }
    g_enbl_cycles++;
    if (__atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE) != epoch ||
        (sio_hw->gpio_in & (1u << WPU_A2P2_GPIO_ENBL)) != 0u ||
        !WPU_PIO_FSTAT_RXEMPTY(WPU_SM_ADDR)) {
        g_dropped_late++;
        if (__atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE) == epoch &&
            g_diag_stage < 2u)
            g_diag_stage = 2u;
        return;
    }
    if (!wpu_a2pico2_slot1_rom_should_drive_at(&g_rom, addr, 1))
        return;
    reply = wpu_a2pico2_slot1_rom_read(&g_rom, addr);
    /* Final epoch re-check immediately before driving D0..D7, with the
     * reset IRQ guarded on this core (the reset handler runs on Core 1;
     * masking IRQs closes the window where a reset between the check
     * and putdata would release D0..D7 under the reply).  On mismatch
     * drop the reply: the lazy sync above resets g_rom on the next
     * exec read, and this cycle's pin/read side effects belong to the
     * pre-reset snapshot that is about to be discarded. */
    irq_state = save_and_disable_interrupts();
    if (__atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE) != epoch) {
        restore_interrupts(irq_state);
        g_dropped_late++;
        return;
    }
    a2pico_putdata(reply);
    restore_interrupts(irq_state);
    g_rom_rd++;
    if (g_diag_stage < 1u)
        g_diag_stage = 1u;
}
#endif

static void __attribute__((noinline, cold)) wpu_slot1_other_cycle(uint32_t pico,
                                                                 uint32_t epoch)
{
    if ((pico & WPU_A2P2_RW_BIT) == 0u) {
        wpu_slot1_write_cycle(pico, epoch);
    }
#if WPU_A2PICO2_SLOT1_EXEC_ROM
    else if (wpu_a2pico2_slot1_rom_should_drive_at(
                 &g_rom, (uint16_t)(pico & 0x0FFFu), 1)) {
        wpu_slot1_exec_read_cycle(pico, epoch);
    }
#endif
    else {
        wpu_slot1_nondevsel_read();
    }
}

static void __attribute__((noinline, cold)) wpu_slot1_drop_late(uint32_t epoch)
{
    g_dropped_late++;
    g_enbl_cycles++;
    g_devsel_rd++;
    /* A non-reset drop (ENBL still high or a newer address cycle) means
     * a late reply was caught: promote the LED diagnostic to stage 2
     * (two blinks).  Reset drops keep the reset handler's stage 0. */
    if (__atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE) == epoch &&
        g_diag_stage < 2u)
        g_diag_stage = 2u;
}

/* Post-reply diagnostic sample and FIFO cursor advance.  Out of line so
 * the hot read path only holds the reply registers before a2pico_putdata(). */
static void __attribute__((noinline)) wpu_slot1_reply_done(uint32_t pico,
                                                          uint32_t reply,
                                                          unsigned reg,
                                                          const uint8_t *sh,
                                                          uint32_t sample)
{
    int enbl_high = (int)((sample >> WPU_A2P2_GPIO_ENBL) & 1u);
    uint32_t dbus = (sample >> WPU_A2P2_GPIO_DATA) & 0xFFu;

    g_last_raw = pico;
    g_last_sample = sample;
    if (enbl_high) {
        if (g_diag_stage < 2u)
            g_diag_stage = 2u;
    } else if (dbus != reply) {
        if (g_diag_stage < 3u)
            g_diag_stage = 3u;
    } else {
        g_diag_stage = 4u;
    }
    /* Advance the FIFO read cursor only AFTER the reply and self-sample
     * (never on the hot path). */
    if (reg == WPU_S1F_REG_FIFO) {
        uint16_t len = (uint16_t)((uint16_t)sh[0xEu] |
                                  ((uint16_t)sh[0xFu] << 8));
        uint16_t pos = (uint16_t)__atomic_load_n(&g_out_pos,
                                                 __ATOMIC_RELAXED);
        if (pos < len) {
            uint8_t next = 0u;
            pos++;
            __atomic_store_n(&g_out_pos, pos, __ATOMIC_RELAXED);
            if (pos < len)
                next = wpu_out_byte(pos);
            __atomic_store_n(&g_fifo_next, (uint32_t)next, __ATOMIC_RELAXED);
        }
    }
    g_enbl_cycles++;
    g_devsel_rd++;
}

/* --- Core 1 bus handler: time-critical read path ---------------------- */
static void __time_critical_func(wpu_slot1_board)(void)
{
    volatile const uint32_t *sio_gpio_in = &sio_hw->gpio_in;

    /* Pin the SIO gpio_in address in a callee-saved register across the
     * loop so the guard needs one ldr instead of rematerializing SIO_BASE. */
    __asm__("" : "+r"(sio_gpio_in));

    for (;;) {
        /* Wait until SM_ADDR has a latched cycle, then snapshot the reset
         * epoch immediately before reading rxf[SM_ADDR]: a RESET that cuts
         * through the check/read bumps g_epoch and the guard below drops
         * the stale cycle instead of driving D0..D7.  The host fake-Pico
         * getaddr hook scripts the wait/dequeue seam itself. */
#if defined(WPU_A2PICO2_FAKE_PICO)
        uint32_t epoch = __atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE);
        uint32_t pico = a2pico_getaddr();
#else
        while (WPU_PIO_FSTAT_RXEMPTY(WPU_SM_ADDR))
            tight_loop_contents();
        uint32_t epoch = __atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE);
        uint32_t pico = pio0->rxf[WPU_SM_ADDR];
#endif
        unsigned reg;
        const uint8_t *sh;
        uint32_t reply;

        /* Cold paths are out-of-line so the DEVSEL read path stays a
         * contiguous <= 20-instruction sequence with zero bl/PRIMASK. */
        if ((pico & WPU_S1F_READ_SEL_MASK) != WPU_S1F_READ_SEL_VALUE) {
            wpu_slot1_other_cycle(pico, epoch);
            continue;
        }

        reg = pico & 0x0Fu;
        sh = __atomic_load_n(&g_active_shadow, __ATOMIC_ACQUIRE);
        reply = (reg == WPU_S1F_REG_FIFO) ? g_fifo_next : sh[reg];

        /* FW-02 stale-reply guard: the reply belongs to the latched cycle
         * only while the reset epoch is unchanged, ENBL is still low (the
         * selected read is still on the bus), and no newer cycle has
         * already arrived in the addr RX FIFO.  Direct register reads, no
         * bl and no interrupt masking on this hot path. */
        if (__atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE) != epoch ||
            (*sio_gpio_in & (1u << WPU_A2P2_GPIO_ENBL)) != 0u ||
            !WPU_PIO_FSTAT_RXEMPTY(WPU_SM_ADDR)) {
            wpu_slot1_drop_late(epoch);
            continue;
        }

        a2pico_putdata(reply); /* hot path ends here */

        /* Post-txf self-sample: zero latency added to the reply.
         * ~10 NOPs (~50 ns at 200 MHz) let the read SM drive
         * D0..D7 before sampling sio_hw->gpio_in once. */
        __asm__ volatile(
            "nop\n\tnop\n\tnop\n\tnop\n\tnop\n\t"
            "nop\n\tnop\n\tnop\n\tnop\n\tnop\n\t");
        {
            uint32_t sample = sio_hw->gpio_in;

            wpu_slot1_reply_done(pico, reply, reg, sh, sample);
        }
    }
}

/* --- Core 0 worker / completion publication --------------------------- */
static void wpu_core0_poll_locked(uint32_t epoch)
{
    uint8_t was_busy;
    uint8_t before_status;

    if (!wpu_a2pico2_slot1_fast_poll_pending(&g_fast))
        return;
    was_busy = g_fast.computing;
    before_status = g_fast.status;
    wpu_a2pico2_slot1_fast_poll(&g_fast);
    if (__atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE) != epoch) {
        /* A reset released the bus around this poll: only the reset-idle
         * bank may be visible; never publish a stale digest/DONE. */
        __atomic_store_n(&g_out_pos, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_fifo_next, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_active_shadow, g_shadow_idle, __ATOMIC_RELEASE);
        return;
    }
    if (g_fast.out_len == 0u ||
        (was_busy != 0u &&
         (before_status != g_fast.status || g_fast.computing == 0u))) {
        /* Empty output or fresh completion: reset the read cursor and
         * publish the first FIFO byte consistently. */
        __atomic_store_n(&g_out_pos, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_fifo_next,
                         g_fast.out_len > 0u ? wpu_out_byte(0u) : 0u,
                         __ATOMIC_RELAXED);
    }
    wpu_shadow_sync_from_fast_locked();
}

static int wpu_core0_step(void)
{
    uint32_t epoch = __atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE);
    uint32_t irq_state;

    /* Core 0 holds g_shadow_lock only with interrupts masked: a USB IRQ
     * can never preempt the holder and stall Core 1 (reset ISR or write
     * path) spinning on the lock. */
    irq_state = save_and_disable_interrupts();
    wpu_shadow_lock();
    if (wpu_a2pico2_slot1_fast_poll_pending(&g_fast))
        wpu_core0_poll_locked(epoch);
    wpu_shadow_unlock();
    restore_interrupts(irq_state);
    return wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u);
}

#if defined(WPU_SELFTEST_BENCH) && WPU_SELFTEST_BENCH
/* --- unseated bench latency self-test (compiled out of normal builds) - */
#include "hardware/structs/m33.h"

#define WPU_SELFTEST_OE_MASK (0xFFu << WPU_A2P2_GPIO_DATA)
#define WPU_SELFTEST_TIMEOUT 100000u

static void wpu_selftest_enbl(int high)
{
    gpio_set_inover(WPU_A2P2_GPIO_ENBL,
                    high ? GPIO_OVERRIDE_HIGH : GPIO_OVERRIDE_LOW);
}

static void wpu_selftest_select(uint16_t addr12, int rw_read)
{
    uint gpio;

    gpio_set_inover(WPU_A2P2_GPIO_RESET, GPIO_OVERRIDE_HIGH);
    for (gpio = 0u; gpio < WPU_A2P2_ADDR_COUNT; gpio++) {
        uint bit = ((uint32_t)addr12 >> gpio) & 1u;
        gpio_set_inover(WPU_A2P2_GPIO_ADDR + gpio,
                        bit ? GPIO_OVERRIDE_HIGH : GPIO_OVERRIDE_LOW);
    }
    for (gpio = 0u; gpio < WPU_A2P2_DATA_COUNT; gpio++)
        gpio_set_inover(WPU_A2P2_GPIO_DATA + gpio, GPIO_OVERRIDE_LOW);
    gpio_set_inover(WPU_A2P2_GPIO_RW,
                    rw_read ? GPIO_OVERRIDE_HIGH : GPIO_OVERRIDE_LOW);
}

static int wpu_selftest_wait_oe(uint32_t want)
{
    uint32_t timeout = WPU_SELFTEST_TIMEOUT;

    while ((pio0->dbg_padoe & WPU_SELFTEST_OE_MASK) != want) {
        if (--timeout == 0u)
            return 0;
    }
    return 1;
}

static int wpu_selftest_measure(uint16_t addr12, uint8_t *byte_out,
                                uint32_t *cycles_out)
{
    uint32_t t0, t1, padout;
    int ok = 1;

    wpu_selftest_select(addr12, 1);
    wpu_selftest_enbl(1);
    sleep_ms(1);
    m33_hw->demcr |= M33_DEMCR_TRCENA_BITS;      /* CoreDebug DEMCR.TRCENA */
    m33_hw->dwt_ctrl |= M33_DWT_CTRL_CYCCNTENA_BITS; /* DWT CTRL.CYCCNTENA */
    m33_hw->dwt_cyccnt = 0u;
    wpu_selftest_enbl(0); /* falling ENBL edge starts the read cycle */
    t0 = m33_hw->dwt_cyccnt;
    if (!wpu_selftest_wait_oe(WPU_SELFTEST_OE_MASK))
        ok = 0;
    t1 = m33_hw->dwt_cyccnt;
    padout = (pio0->dbg_padout >> WPU_A2P2_GPIO_DATA) & 0xFFu;
    *byte_out = (uint8_t)padout;
    *cycles_out = (uint32_t)(t1 - t0);
    wpu_selftest_enbl(1); /* rising ENBL ends the cycle and releases OE */
    if (!wpu_selftest_wait_oe(0u))
        ok = 0;
    return ok;
}

static uint8_t wpu_selftest_iosel_oe(void)
{
    uint8_t oe;
    volatile unsigned i;

    wpu_selftest_select(0x100u, 1); /* non-Slot-1-DEVSEL $C100 read */
    wpu_selftest_enbl(1);
    sleep_ms(1);
    wpu_selftest_enbl(0);
    for (i = 0u; i < 200u; i++) {
        /* Give the same window a DEVSEL reply would have used. */
    }
    oe = (uint8_t)((pio0->dbg_padoe >> WPU_A2P2_GPIO_DATA) & 0xFFu);
    wpu_selftest_enbl(1);
    (void)wpu_selftest_wait_oe(0u);
    return oe;
}

static void __attribute__((noreturn)) wpu_selftest_run(void)
{
    static const uint16_t reg_addr[4] = {0x090u, 0x091u, 0x092u, 0x093u};
    /* A2-4001 FW-01: not static -- caps() is a runtime call, so a
     * static initializer is not a constant expression. */
    const uint8_t reg_expect[4] = {
        WPU_S1F_ID0, WPU_S1F_ID1, WPU_S1F_SLOT,
        wpu_a2pico2_slot1_fast_caps_for(&g_fast)
    };
    uint8_t got[4] = {0u, 0u, 0u, 0u};

    gpio_set_inover(WPU_A2P2_GPIO_RESET, GPIO_OVERRIDE_HIGH);
    wpu_selftest_enbl(1);
    sleep_ms(1);

    for (;;) {
        uint32_t min_cycles = 0xFFFFFFFFu;
        uint32_t max_cycles = 0u;
        uint32_t ns_max;
        uint8_t iosel_oe = 0u;
        unsigned pass = 1u;
        unsigned iter, r;

        for (iter = 0u; iter < 16u; iter++) {
            for (r = 0u; r < 4u; r++) {
                uint8_t byte = 0u;
                uint32_t cycles = 0u;

                if (!wpu_selftest_measure(reg_addr[r], &byte, &cycles) ||
                    byte != reg_expect[r])
                    pass = 0u;
                got[r] = byte;
                if (cycles < min_cycles)
                    min_cycles = cycles;
                if (cycles > max_cycles)
                    max_cycles = cycles;
            }
            iosel_oe = wpu_selftest_iosel_oe();
            if (iosel_oe != 0u)
                pass = 0u;
        }
        if (min_cycles == 0xFFFFFFFFu) {
            min_cycles = 0u;
            pass = 0u;
        }
        ns_max = max_cycles * 5u; /* 200 MHz system clock: 5 ns/cycle */
        if (max_cycles >= 40u || ns_max >= 200u)
            pass = 0u;
        printf("SELFTEST pass=%u min_cycles=%lu max_cycles=%lu ns_max=%lu id0=0x%02x id1=0x%02x slot=0x%02x caps=0x%02x iosel_oe=0x%02x\n",
               pass, (unsigned long)min_cycles, (unsigned long)max_cycles,
               (unsigned long)ns_max, got[0], got[1], got[2], got[3],
               iosel_oe);
        sleep_ms(2000);
    }
}
#endif /* WPU_SELFTEST_BENCH */

static void __attribute__((noreturn)) wpu_bus_silent_forever(void)
{
    g_armed = 0u;
    g_sm_enabled = 0u;
    for (;;) {
        wpu_led_tick(time_us_32() / 1000u); /* LED OFF, no GPIO touch */
        wpu_heartbeat_unarmed_tick(time_us_32() / 1000u);
        sleep_ms(1);
    }
}

int main(void)
{
    wpu_bus_safe_result_t safe_result;

    stdio_init_all();

#if defined(WPU_SELFTEST_BENCH) && WPU_SELFTEST_BENCH
    printf("wpu-rp2350-a2pico2-slot1-selftest: unseated bench latency self-test (no boot ROM)\n");
#elif defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
#if WPU_A2PICO2_SLOT1_EXEC_ROM
    printf("wpu-rp2350-a2pico2-slot1-exec: Slot 1 fast WPU + bounded $C180 template (no boot ROM)\n");
#else
    printf("wpu-rp2350-a2pico2-slot1-armed: Slot 1 DEVSEL-only fast WPU (no boot ROM)\n");
#endif
#else
    printf("wpu-rp2350-a2pico2-slot1: Slot 1 DEVSEL-only WPU (no boot ROM)\n");
#endif

    /* A2-4294: Core-0-owned gfx arena init before fast-plane reset; the
     * reset hook then invalidates shadows/clears publication state. */
    wpu_gfx_slot1_init();
    wpu_a2pico2_slot1_fast_reset(&g_fast);
    wpu_shadow_init();
#if WPU_A2PICO2_SLOT1_EXEC_ROM
    wpu_a2pico2_slot1_rom_init(&g_rom);
    g_rom_rd = 0u;
    g_rom_epoch = __atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE);
    g_rom_epoch_valid = 0u;
#endif

    /* Runtime board-variant gate BEFORE the continuity gate/a2pico_init():
     * an armed RP2350B image on a QFN-60 Lite part (package_sel bit 0)
     * must stay in the bus-silent loop forever: no PIO/GPIO setup and no
     * Core-1 launch.  PICO_RP2350A only enforces the build header. */
    if (!wpu_a2pico2_slot1_supported(sysinfo_hw->package_sel, PICO_RP2350A))
        wpu_bus_silent_forever();

    /* Continuity gate BEFORE a2pico_init(): UNPROBED returns without
     * touching a single pin, so a2pico_init() is never called in the
     * default pico-slot1 build and the card stays bus-silent forever. */
    safe_result = wpu_bus_safe_start(&g_safe,
                                     wpu_a2pico2_slot1_active_board(),
                                     &wpu_gpio_ops, NULL);
    if (safe_result != WPU_BUS_SAFE_LOCKED)
        wpu_bus_silent_forever();

    /* Locked (armed / selftest): onboard LED output OFF, reset handler
     * registered, then vendored upstream a2pico_init() sets up PIO0,
     * pads, clock and launches Core 1 with wpu_slot1_board(). */
    wpu_led_init();
    __atomic_store_n(&g_diag_stage, 0u, __ATOMIC_RELAXED);
#if defined(WPU_SELFTEST_BENCH) && WPU_SELFTEST_BENCH
    /* Unseated bench test: force /RESET high BEFORE a2pico_init() so
     * upstream a2_core1() deterministically sees gpio_get(GPIO_RESET)
     * high and calls a2_reset(RISE) to arm PIO0 SMs. */
    gpio_set_inover(WPU_A2P2_GPIO_RESET, GPIO_OVERRIDE_HIGH);
#endif
    a2pico_resethandler(wpu_reset_handler);
    a2pico_init(wpu_slot1_board);

#if defined(WPU_SELFTEST_BENCH) && WPU_SELFTEST_BENCH
    wpu_selftest_run(); /* never returns */
#else
    for (;;) {
        uint32_t now_ms = time_us_32() / 1000u;

        wpu_led_tick(now_ms);
        wpu_heartbeat_armed_tick(now_ms);
        if (wpu_core0_step() == 0) {
            sleep_ms(1);
        }
    }
#endif
}
