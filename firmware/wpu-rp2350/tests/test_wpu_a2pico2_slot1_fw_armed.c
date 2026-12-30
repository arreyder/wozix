/* test_wpu_a2pico2_slot1_fw_armed.c - host tests for the armed Slot-1
 * firmware wrapper on the vendored upstream a2pico2 core (A2-3659).
 *
 * Covers:
 *   - runtime UNPROBED gate in an armed-capable build (never a2pico_init)
 *   - armed init on the real vendored a2pico_init/a2_core1/a2_reset path
 *   - shadow-bank $C090-$C09F reads, non-DEVSEL zero-drive, writes
 *   - FIFO drain cursor advance AFTER putdata (SHA-256 "abc", partial drain)
 *   - reset-abort: result ready before poll, abort mid-hash, cut write wait
 *   - bounded write wait timeout
 *   - 4-stage diagnostic promotion + GPIO 28 LED blink cadence
 *   - reset handler / reset release shadow + LED behavior
 *   - Core 0 5 s heartbeat cadence while worker busy
 *   - A2-4112: dynamic-runtime rt_out (32/256/512 B) FIFO drain over the
 *     real Core-1 shadow + reply_done + core0_poll path, SHA interleave,
 *     CTRL.RESET and bus RESET mid-drain
 */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "fake_pico.h"
#include "hardware/structs/busctrl.h"
#include "wpu_a2pico2_slot1.h"
#include "wpu_a2pico2_slot1_fast.h"
#include "wpu_a2pico2_slot1_gfx.h"
#include "wpu_a2pico2_slot1_rom.h"
#include "wpu_gpio_safe.h"

#ifndef WPU_A2PICO2_SLOT1_EXEC_ROM
#define WPU_A2PICO2_SLOT1_EXEC_ROM 0
#endif

static const wpu_board_t *test_active_board(void);
static int g_test_use_unprobed;

#define wpu_a2pico2_slot1_active_board test_active_board
#define main wpu_fw_main
#include "../pico/main_a2pico2_slot1.c"
#undef main

static const wpu_board_t *test_active_board(void)
{
    return g_test_use_unprobed ? wpu_board_a2pico2_slot1()
                               : wpu_board_a2pico2_slot1_armed();
}

static int checks;
static int failures;

#if WPU_SLOT1_ACTIVITY_LED
#define LED_CHECK(cond) do { (void)(cond); } while (0)
#else
#define LED_CHECK(cond) CHECK(cond)
#endif

#define CHECK(cond)                                                       \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            failures++;                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,       \
                    #cond);                                               \
        }                                                                 \
    } while (0)

#define REG(r) ((uint16_t)(0x0090u + (r)))
#define SIM_DATA_MASK (0xFFu << WPU_A2P2_GPIO_DATA)

/* Fake-pico PIO simulator for the vendored upstream `read` program
 * (a2pico2.pio): pull block -> out pins -> mov pindirs,~null ->
 * wait 1 ENBL -> mov pindirs,null.  It models why the firmware guard
 * must drop a late reply before it ever reaches the read SM TX FIFO. */
static int sim_capture;
static uint8_t sim_fifo[16];
static unsigned sim_fifo_head;
static unsigned sim_fifo_count;
static unsigned sim_pc;
static uint8_t sim_osr;
static unsigned sim_drives;

static void sim_reset_state(void)
{
    sim_capture = 0;
    sim_fifo_head = 0u;
    sim_fifo_count = 0u;
    sim_pc = 0u;
    sim_osr = 0u;
    sim_drives = 0u;
    fake_state.pindirs &= ~SIM_DATA_MASK;
}

static void sim_fifo_push(uint8_t b)
{
    unsigned tail;

    if (sim_fifo_count >= sizeof(sim_fifo) / sizeof(sim_fifo[0]))
        return;
    tail = (sim_fifo_head + sim_fifo_count) %
           (unsigned)(sizeof(sim_fifo) / sizeof(sim_fifo[0]));
    sim_fifo[tail] = b;
    sim_fifo_count++;
}

static void sim_read_step(void)
{
    switch (sim_pc) {
    case 0u:
        if (sim_fifo_count != 0u) {
            sim_osr = sim_fifo[sim_fifo_head];
            sim_fifo_head = (sim_fifo_head + 1u) %
                (unsigned)(sizeof(sim_fifo) / sizeof(sim_fifo[0]));
            sim_fifo_count--;
            sim_pc = 1u;
        }
        break;
    case 1u:
        sim_pc = 2u;
        break;
    case 2u:
        fake_state.pindirs |= SIM_DATA_MASK;
        sim_drives++;
        sim_pc = 3u;
        break;
    case 3u:
        if ((fake_sio_hw.gpio_in & (1u << WPU_A2P2_GPIO_ENBL)) != 0u)
            sim_pc = 4u;
        break;
    default:
        fake_state.pindirs &= ~SIM_DATA_MASK;
        sim_pc = 0u;
        break;
    }
}

static void sim_read_run(unsigned steps)
{
    while (steps-- != 0u)
        sim_read_step();
}

enum op_kind {
    OP_READ = 1,
    OP_READ_NONE,
    OP_WRITE,
    OP_WRITE_NODATA,
    OP_SERVICE,
    OP_WORKER,
    OP_WORKER_SERVICE,
    OP_RESET_PULSE,
    OP_RESET_LOW,
    OP_RESET_RISE,
    OP_SET_SAMPLE,
    OP_DROP_ENBL_HIGH,
    OP_DROP_EPOCH,
    OP_DROP_FSTAT_NONEMPTY,
    OP_EXPECT_UNARMED,
    OP_RESET_COALESCED
};

enum sample_mode { SAMPLE_MATCH = 0, SAMPLE_LATE, SAMPLE_MISMATCH };

typedef struct {
    int kind;
    uint16_t addr;
    uint8_t val;
    uint8_t expect;
    uint32_t budget;
} script_op_t;

static script_op_t script_buf[512];
static unsigned script_len;
static unsigned script_pc;
static int script_ended;
static int pending_read;
static uint8_t pending_expect;
static int pending_none;
static unsigned none_putdata_before;
static int sample_mode;
static int reset_on_write_spin;

static void reset_prod_globals(void)
{
    wpu_a2pico2_slot1_fast_reset(&g_fast);
    wpu_shadow_init();
    g_devsel_rd = 0u;
    g_devsel_wr = 0u;
    g_resets = 0u;
    g_enbl_cycles = 0u;
    g_dropped_late = 0u;
    g_epoch = 0u;
    g_diag_stage = 0u;
    g_last_raw = 0u;
    g_last_sample = 0u;
    g_sm_enabled = 0u;
    g_armed = 0u;
    g_out_pos = 0u;
    g_fifo_next = 0u;
    g_shadow_lock = 0u;
    g_led_gpio = (int)WPU_A2P2_GPIO_LED;
    g_led_state = 0;
    g_last_heartbeat_ms = 0u;
    g_heartbeat_printed = 0;
    memset(&g_safe, 0, sizeof(g_safe));
#if WPU_A2PICO2_SLOT1_EXEC_ROM
    wpu_a2pico2_slot1_rom_init(&g_rom);
    g_rom_rd = 0u;
    g_rom_epoch = 0u; /* mirrors production init */
    g_rom_epoch_valid = 0u;
#endif
}

static void emit_kind(int kind, uint16_t addr, uint8_t val, uint8_t expect,
                      uint32_t budget)
{
    if (script_len >= sizeof(script_buf) / sizeof(script_buf[0])) {
        CHECK(0);
        return;
    }
    script_buf[script_len].kind = kind;
    script_buf[script_len].addr = addr;
    script_buf[script_len].val = val;
    script_buf[script_len].expect = expect;
    script_buf[script_len].budget = budget;
    script_len++;
}

static void emit_read(uint16_t addr, uint8_t expect)
{
    emit_kind(OP_READ, addr, 0u, expect, 0u);
}
static void emit_read_none(uint16_t addr)
{
    emit_kind(OP_READ_NONE, addr, 0u, 0u, 0u);
}
static void emit_write(uint16_t addr, uint8_t val)
{
    emit_kind(OP_WRITE, addr, val, 0u, 0u);
}
static void emit_write_nodata(uint16_t addr)
{
    emit_kind(OP_WRITE_NODATA, addr, 0u, 0u, 0u);
}
static void emit_service(void)
{
    emit_kind(OP_SERVICE, 0u, 0u, 0u, 0u);
}
static void emit_worker(uint32_t budget)
{
    emit_kind(OP_WORKER, 0u, 0u, 0u, budget);
}
static void emit_worker_service(uint32_t guard)
{
    emit_kind(OP_WORKER_SERVICE, 0u, 0u, 0u, guard);
}
static void emit_reset_pulse(void)
{
    emit_kind(OP_RESET_PULSE, 0u, 0u, 0u, 0u);
}
static void emit_reset_low(void)
{
    emit_kind(OP_RESET_LOW, 0u, 0u, 0u, 0u);
}
static void emit_reset_rise(void)
{
    emit_kind(OP_RESET_RISE, 0u, 0u, 0u, 0u);
}
static void emit_sample(int mode)
{
    emit_kind(OP_SET_SAMPLE, 0u, (uint8_t)mode, 0u, 0u);
}
static void emit_drop_enbl_high(uint16_t addr)
{
    emit_kind(OP_DROP_ENBL_HIGH, addr, 0u, 0u, 0u);
}
static void emit_drop_epoch(uint16_t addr)
{
    emit_kind(OP_DROP_EPOCH, addr, 0u, 0u, 0u);
}
static void emit_drop_fstat_nonempty(uint16_t addr)
{
    emit_kind(OP_DROP_FSTAT_NONEMPTY, addr, 0u, 0u, 0u);
}
static void emit_expect_unarmed(void)
{
    emit_kind(OP_EXPECT_UNARMED, 0u, 0u, 0u, 0u);
}
static void emit_reset_coalesced(void)
{
    emit_kind(OP_RESET_COALESCED, 0u, 0u, 0u, 0u);
}

static uint32_t make_cycle(uint16_t addr, int rw_read)
{
    uint32_t w = 0u;
    unsigned i;

    for (i = 0u; i < 12u; i++)
        if (((uint32_t)addr >> i) & 1u)
            w |= 1u << i;
    if (rw_read)
        w |= WPU_A2P2_RW_BIT;
    return w;
}

static int harness_spin_hook(unsigned spins)
{
    (void)spins;
    if (reset_on_write_spin) {
        reset_on_write_spin = 0;
        fake_set_reset_level(0);
        fake_set_reset_level(1);
    }
    return 0;
}

static uint32_t harness_getaddr(void)
{
    if (pending_none) {
        CHECK(fake_state.putdata_calls == none_putdata_before);
        pending_none = 0;
    }
    for (;;) {
        const script_op_t *op;

        if (script_pc >= script_len) {
            CHECK(pending_read == 0);
            script_ended = 1;
            longjmp(fake_state.done, 1);
        }
        op = &script_buf[script_pc++];
        switch (op->kind) {
        case OP_READ:
            pending_read = 1;
            pending_expect = op->expect;
            /* A fresh selected cycle has ENBL low and SM_ADDR RXEMPTY
             * after dequeue, with SM_WRITE RXEMPTY too. */
            fake_sio_hw.gpio_in &= ~(1u << WPU_A2P2_GPIO_ENBL);
            fake_pio0.fstat = (1u << (PIO_FSTAT_RXEMPTY_LSB + 0u)) |
                              (1u << (PIO_FSTAT_RXEMPTY_LSB + 2u));
            return make_cycle(op->addr, 1);
        case OP_READ_NONE:
            pending_none = 1;
            none_putdata_before = fake_state.putdata_calls;
            fake_sio_hw.gpio_in &= ~(1u << WPU_A2P2_GPIO_ENBL);
            fake_pio0.fstat = (1u << (PIO_FSTAT_RXEMPTY_LSB + 0u)) |
                              (1u << (PIO_FSTAT_RXEMPTY_LSB + 2u));
            return make_cycle(op->addr, 1);
        case OP_DROP_ENBL_HIGH:
            pending_none = 1;
            none_putdata_before = fake_state.putdata_calls;
            fake_pio0.fstat = (1u << (PIO_FSTAT_RXEMPTY_LSB + 0u)) |
                              (1u << (PIO_FSTAT_RXEMPTY_LSB + 2u));
            fake_sio_hw.gpio_in = 1u << WPU_A2P2_GPIO_ENBL;
            return make_cycle(op->addr, 1);
        case OP_DROP_EPOCH:
            pending_none = 1;
            none_putdata_before = fake_state.putdata_calls;
            fake_pio0.fstat = (1u << (PIO_FSTAT_RXEMPTY_LSB + 0u)) |
                              (1u << (PIO_FSTAT_RXEMPTY_LSB + 2u));
            fake_sio_hw.gpio_in = 0u;
            /* RESET pulse between the epoch snapshot and the reply guard. */
            fake_set_reset_level(0);
            fake_set_reset_level(1);
            return make_cycle(op->addr, 1);
        case OP_DROP_FSTAT_NONEMPTY:
            pending_none = 1;
            none_putdata_before = fake_state.putdata_calls;
            /* SM_ADDR not empty: a newer address cycle already arrived. */
            fake_pio0.fstat = (1u << (PIO_FSTAT_RXEMPTY_LSB + 2u));
            fake_sio_hw.gpio_in = 0u;
            return make_cycle(op->addr, 1);
        case OP_EXPECT_UNARMED:
            CHECK(g_armed == 0u);
            CHECK(g_sm_enabled == 0u);
            CHECK(fake_state.cb_on == 1);
            CHECK(fake_state.sm_enabled_pio0 == 0u);
            CHECK((fake_state.pindirs & SIM_DATA_MASK) == 0u);
            continue;
        case OP_RESET_COALESCED:
            fake_state.masked = 1;
            fake_set_reset_level(0);
            fake_set_reset_level(1);
            fake_state.masked = 0;
            fake_deliver_irq(); /* one callback with FALL|RISE pending */
            continue;
        case OP_WRITE:
            fake_pio0.fstat = 0u;
            fake_pio0.rxf[2] = op->val;
            return make_cycle(op->addr, 0);
        case OP_WRITE_NODATA:
            fake_pio0.fstat = (1u << (PIO_FSTAT_RXEMPTY_LSB + 2u));
            fake_pio0.rxf[2] = 0xEEu;
            return make_cycle(op->addr, 0);
        case OP_SERVICE:
            (void)wpu_core0_step();
            continue;
        case OP_WORKER:
            (void)wpu_a2pico2_slot1_fast_worker_step(
                &g_fast, (uint16_t)(op->budget != 0u ? op->budget : 64u));
            continue;
        case OP_WORKER_SERVICE: {
            uint32_t guard = op->budget != 0u ? op->budget : 4000u;
            while (guard-- != 0u && wpu_a2pico2_slot1_fast_busy(&g_fast))
                (void)wpu_core0_step();
            (void)wpu_core0_step();
            continue;
        }
        case OP_SET_SAMPLE:
            sample_mode = (int)op->val;
            continue;
        case OP_RESET_PULSE:
            fake_set_reset_level(0);
            fake_set_reset_level(1);
            continue;
        case OP_RESET_LOW:
            fake_set_reset_level(0);
            continue;
        case OP_RESET_RISE:
            fake_set_reset_level(1);
            continue;
        default:
            CHECK(0);
            continue;
        }
    }
}

static void harness_putdata(uint32_t data)
{
    if (sim_capture)
        sim_fifo_push((uint8_t)(data & 0xFFu));
    CHECK(pending_read != 0);
    if (pending_read) {
        if ((data & 0xFFu) != pending_expect)
            fprintf(stderr, "putdata mismatch script_pc=%u got=0x%02x expect=0x%02x\n",
                    script_pc, (unsigned)(data & 0xFFu), (unsigned)pending_expect);
        CHECK((data & 0xFFu) == pending_expect);
        pending_read = 0;
    }
    switch (sample_mode) {
    case SAMPLE_MATCH:
        fake_sio_hw.gpio_in = (data & 0xFFu) << WPU_A2P2_GPIO_DATA;
        break;
    case SAMPLE_LATE:
        fake_sio_hw.gpio_in =
            (1u << WPU_A2P2_GPIO_ENBL) |
            ((data & 0xFFu) << WPU_A2P2_GPIO_DATA);
        break;
    default:
        fake_sio_hw.gpio_in =
            ((data ^ 0x5Au) & 0xFFu) << WPU_A2P2_GPIO_DATA;
        break;
    }
}

static void install_hooks(void)
{
    fake_state.spin_hook = harness_spin_hook;
    fake_state.getaddr_hook = harness_getaddr;
    fake_state.putdata_hook = harness_putdata;
}

static void reset_script(void)
{
    script_len = 0u;
    script_pc = 0u;
    script_ended = 0;
    pending_read = 0;
    pending_none = 0;
    sample_mode = SAMPLE_MATCH;
    reset_on_write_spin = 0;
}

static void run_script(void)
{
    CHECK(script_ended == 0);
    script_pc = 0u;
    script_ended = 0;
    pending_read = 0;
    pending_none = 0;
    fake_state.spins = 0u;
    if (setjmp(fake_state.done) == 0)
        wpu_slot1_board();
    CHECK(script_ended == 1);
    CHECK(pending_read == 0);
    CHECK(pending_none == 0);
}

/* Fresh fake SDK + production state, main's bus-lock/LED path, real
 * vendored a2pico_init(), then upstream a2_core1() with RESET high so
 * a2_reset(RISE) arms the SMs and calls wpu_reset_handler(false). */
static void harness_arm_core1(void)
{
    fake_state_reset();
    reset_prod_globals();
    install_hooks();
    reset_script();
    fake_state.reset_level = 1;
    wpu_led_init();
    CHECK(g_led_gpio == 28);
    fake_state.clock_khz = 0u;
    fake_state.clock_set_calls = 0u;

    a2pico_init(wpu_slot1_board);
    CHECK(fake_state.clock_set_calls == 1u);
    CHECK(fake_state.clock_khz == 200000u);
    CHECK(fake_state.adc_init_calls == 1u);
    CHECK(fake_state.core1_launch_calls == 1u);
    CHECK(fake_state.core1_entry != NULL);
    CHECK(fake_state.pio_prog_added == 3u);
    CHECK(fake_state.sm_claim_pio0 == 0xFu);
    CHECK(fake_state.sm_enabled_pio0 == 0u);
    CHECK(fake_busctrl.priority == BUSCTRL_BUS_PRIORITY_PROC1_BITS);

    if (setjmp(fake_state.done) == 0)
        fake_state.core1_entry();
    CHECK(script_ended == 1);
    CHECK(fake_state.cb_on == 1);
    CHECK(fake_state.cb != NULL);
    CHECK(fake_state.sm_enabled_pio0 == 0x7u);
    CHECK(fake_state.pio_sm_init_calls == 3u);
    CHECK(g_armed == 1u);
    CHECK(g_sm_enabled == 1u);
    CHECK(g_epoch == 1u);
    CHECK(g_diag_stage == 0u);
    CHECK(g_led_state == 0);
    LED_CHECK(fake_state.out_level[28] == 0);
}

static void test_sleep_hook(uint32_t ms);

static void test_armed_main_unprobed_gate_and_init(void)
{
    int jumped;
    unsigned i;

    /* Runtime gate in the armed build: if the active descriptor is
     * UNPROBED, a2pico_init() must NOT be called. */
    g_test_use_unprobed = 1;
    fake_state_reset();
    reset_prod_globals();
    install_hooks();
    reset_script();
    fake_state.sleep_hook = test_sleep_hook;

    jumped = setjmp(fake_state.done);
    if (jumped == 0)
        wpu_fw_main();
    CHECK(jumped != 0);
    CHECK(wpu_bus_safe_locked(&g_safe) == 0);
    CHECK(g_armed == 0u);
    CHECK(g_sm_enabled == 0u);
    CHECK(g_active_shadow == g_shadow_idle);
    CHECK(fake_state.core1_launch_calls == 0u);
    CHECK(fake_state.pio_prog_added == 0u);
    CHECK(fake_state.pio_gpio_init_calls == 0u);
    CHECK(fake_state.sm_claim_pio0 == 0u);
    CHECK(fake_state.gpio_init_calls == 0u);
    CHECK(fake_state.gpio_put_calls == 0u);
    CHECK(fake_state.clock_set_calls == 0u);
    CHECK(fake_state.adc_init_calls == 0u);
    for (i = 0u; i < 48u; i++)
        CHECK(fake_state.func[i] == -1);

    /* Armed descriptor: main locks, initializes LED, calls a2pico_init
     * (recorded core1 entry) and reaches the Core 0 loop. */
    g_test_use_unprobed = 0;
    fake_state_reset();
    reset_prod_globals();
    install_hooks();
    reset_script();
    fake_state.sleep_hook = test_sleep_hook;
    jumped = setjmp(fake_state.done);
    if (jumped == 0)
        wpu_fw_main();
    CHECK(jumped != 0);
    CHECK(wpu_bus_safe_locked(&g_safe) == 1);
    CHECK(fake_state.clock_set_calls == 1u);
    CHECK(fake_state.clock_khz == 200000u);
    CHECK(fake_state.adc_init_calls == 1u);
    CHECK(fake_state.core1_launch_calls == 1u);
    CHECK(fake_state.core1_entry != NULL);
    CHECK(fake_state.pio_prog_added == 3u);
    CHECK(fake_state.sm_claim_pio0 == 0xFu);
    CHECK(fake_state.sm_enabled_pio0 == 0u);
    CHECK(fake_busctrl.priority == BUSCTRL_BUS_PRIORITY_PROC1_BITS);
    CHECK(fake_state.pio_pindirs_calls >= 1u);
    CHECK(fake_state.gpio_init_calls >= 4u);
    CHECK(fake_state.gpio_put_calls >= 3u); /* IRQ low, LED low x2 */
    CHECK(g_led_gpio == 28);
    CHECK(fake_state.dir[28] == 1);
    LED_CHECK(fake_state.out_level[28] == 0);
    CHECK(fake_state.func[WPU_A2P2_GPIO_PHI0] == GPIO_FUNC_PIO0);
    for (i = 0u; i < 12u; i++) {
        uint gpio = WPU_A2P2_GPIO_ADDR + i;
        CHECK(fake_state.func[gpio] == GPIO_FUNC_PIO0);
        CHECK(fake_state.pulls_disabled[gpio] == 1);
        CHECK(fake_state.hyst[gpio] == 0);
        CHECK(fake_state.drive[gpio] == GPIO_DRIVE_STRENGTH_12MA);
    }
    for (i = 0u; i < 8u; i++) {
        uint gpio = WPU_A2P2_GPIO_DATA + i;
        CHECK(fake_state.func[gpio] == GPIO_FUNC_PIO0);
        CHECK(fake_state.pulls_disabled[gpio] == 1);
        CHECK(fake_state.hyst[gpio] == 0);
        CHECK(fake_state.drive[gpio] == GPIO_DRIVE_STRENGTH_12MA);
    }
    CHECK(fake_state.func[WPU_A2P2_GPIO_RW] == GPIO_FUNC_PIO0);
    CHECK(fake_state.pulls_disabled[WPU_A2P2_GPIO_RW] == 1);
    CHECK(fake_state.hyst[WPU_A2P2_GPIO_RW] == 0);
    CHECK(fake_state.drive[WPU_A2P2_GPIO_RW] == GPIO_DRIVE_STRENGTH_12MA);
    CHECK(fake_state.func[WPU_A2P2_GPIO_ENBL] == GPIO_FUNC_PIO0);
    CHECK(fake_state.pulls_disabled[WPU_A2P2_GPIO_ENBL] == 1);
    CHECK(fake_state.func[WPU_A2P2_GPIO_RESET] == GPIO_FUNC_SIO);
    CHECK(fake_state.pulls_disabled[WPU_A2P2_GPIO_RESET] == 1);
    CHECK(fake_state.func[0] == GPIO_FUNC_SIO);
    CHECK(fake_state.pulls_disabled[0] == 1);
    CHECK(fake_state.drive[0] == GPIO_DRIVE_STRENGTH_12MA);
    CHECK(fake_state.out_level[0] == 0);
    CHECK(fake_state.gpio_put_calls >= 2u);
    CHECK(g_armed == 0u); /* core1 entry not run yet in this host test */
}

static void test_sleep_hook(uint32_t ms)
{
    (void)ms;
    longjmp(fake_state.done, 1);
}

static void test_shadow_reads_nondevsel_and_diag(void)
{
    unsigned i;

    harness_arm_core1();

    /* Stage 0: armed, solid LED ON. */
    wpu_led_tick(0u);
    LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(250u);
    LED_CHECK(fake_state.out_level[28] == 1);

    /* Non-DEVSEL reads ($C100, $C800, and $C180 in the default/armed
     * build) never call putdata and promote stage 0 -> 1.  In the opt-in
     * exec build $C180 is served by the separate cold template path and
     * is covered by test_exec_rom_template_and_reset below. */
    reset_script();
    emit_read_none(0x0100u);
    emit_read_none(0x0800u);
#if !WPU_A2PICO2_SLOT1_EXEC_ROM
    emit_read_none(0x0180u);
#endif
    run_script();
    CHECK(fake_state.putdata_calls == 0u);
    CHECK(g_diag_stage == 1u);
    CHECK(g_enbl_cycles == (WPU_A2PICO2_SLOT1_EXEC_ROM ? 2u : 3u));
    CHECK(g_devsel_rd == 0u);
    CHECK(g_last_raw == 0u);
    CHECK(g_last_sample == 0u);

    /* Stage 1 LED: 200 on / 200 off / 1000 pause (period 1400). */
    wpu_led_tick(0u);    LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(199u);  LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(200u);  LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(399u);  LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(400u);  LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(1399u); LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(1400u); LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(1600u); LED_CHECK(fake_state.out_level[28] == 0);

    /* Discovery reads from the shadow bank; stage 1 -> 2 on late sample. */
    reset_script();
    emit_sample(SAMPLE_LATE);
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    emit_read(REG(WPU_S1F_REG_ID1), WPU_S1F_ID1);
    emit_read(REG(WPU_S1F_REG_SLOT), WPU_S1F_SLOT);
    emit_read(REG(WPU_S1F_REG_CAPS), wpu_a2pico2_slot1_fast_caps());
    run_script();
    CHECK(fake_state.putdata_calls == 4u);
    CHECK(g_diag_stage == 2u);
    CHECK(g_devsel_rd == 4u);
    CHECK(g_enbl_cycles == (WPU_A2PICO2_SLOT1_EXEC_ROM ? 6u : 7u));
    CHECK(g_last_raw == make_cycle(REG(WPU_S1F_REG_CAPS), 1));
    CHECK(g_last_sample ==
          ((1u << WPU_A2P2_GPIO_ENBL) | ((uint32_t)wpu_a2pico2_slot1_fast_caps() << 14)));

    /* Stage 2 LED: 2 blinks (period 1800). */
    wpu_led_tick(0u);    LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(199u);  LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(200u);  LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(400u);  LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(600u);  LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(1799u); LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(1800u); LED_CHECK(fake_state.out_level[28] == 1);

    /* ENBL low but D0..D7 mismatch: stage 2 -> 3. */
    reset_script();
    emit_sample(SAMPLE_MISMATCH);
    emit_read(REG(WPU_S1F_REG_STATUS), 0u);
    run_script();
    CHECK(g_diag_stage == 3u);
    CHECK(g_last_sample ==
          (((uint32_t)(0u ^ 0x5Au)) << WPU_A2P2_GPIO_DATA));

    /* Stage 3 LED: 3 blinks (period 2200). */
    wpu_led_tick(0u);    LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(200u);  LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(400u);  LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(600u);  LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(800u);  LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(1000u); LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(2199u); LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(2200u); LED_CHECK(fake_state.out_level[28] == 1);

    /* ENBL low and D0..D7 matches reply: stage -> 4 (promoted). */
    reset_script();
    emit_sample(SAMPLE_MATCH);
    emit_read(REG(WPU_S1F_REG_SLOT), WPU_S1F_SLOT);
    run_script();
    CHECK(g_diag_stage == 4u);
    CHECK(g_last_sample == ((uint32_t)WPU_S1F_SLOT << WPU_A2P2_GPIO_DATA));

    /* Stage 4 LED: 4 blinks (period 2600). */
    wpu_led_tick(0u);    LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(200u);  LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(400u);  LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(600u);  LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(800u);  LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(1000u); LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(1200u); LED_CHECK(fake_state.out_level[28] == 1);
    wpu_led_tick(1400u); LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(1600u); LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(2599u); LED_CHECK(fake_state.out_level[28] == 0);
    wpu_led_tick(2600u); LED_CHECK(fake_state.out_level[28] == 1);

    /* Mismatch/late after stage 4 keeps stage 4. */
    reset_script();
    emit_sample(SAMPLE_MISMATCH);
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    run_script();
    CHECK(g_diag_stage == 4u);
    reset_script();
    emit_sample(SAMPLE_LATE);
    emit_read(REG(WPU_S1F_REG_ID1), WPU_S1F_ID1);
    run_script();
    CHECK(g_diag_stage == 4u);

    /* All 16 shadow registers readable without a2pico_init crash. */
    reset_script();
    for (i = 0u; i < 16u; i++)
        emit_read(REG(i), i == 0u ? WPU_S1F_ID0
                                  : i == 1u ? WPU_S1F_ID1
                                  : i == 2u ? WPU_S1F_SLOT
                                  : i == 3u ? wpu_a2pico2_slot1_fast_caps() : 0u);
    run_script();
    CHECK(fake_state.putdata_calls == 4u + 1u + 1u + 1u + 1u + 16u);
}

static const uint8_t SHA256_ABC[32] = {
    0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
    0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
    0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
    0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
};

static void test_shadow_write_sha_transaction_and_fifo_drain(void)
{
    unsigned i;

    harness_arm_core1();
    CHECK(g_active_shadow == g_shadow_idle);

    reset_script();
    /* Stage "abc", OP=SHA256, IN_LEN=3, START. */
    emit_write(REG(WPU_S1F_REG_FIFO), 'a');
    emit_write(REG(WPU_S1F_REG_FIFO), 'b');
    emit_write(REG(WPU_S1F_REG_FIFO), 'c');
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_SHA256);
    emit_write(REG(WPU_S1F_REG_LENLO), 3u);
    emit_write(REG(WPU_S1F_REG_LENHI), 0u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    /* BUSY is visible immediately from the shadow bank. */
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_BUSY);
    emit_read(REG(WPU_S1F_REG_LENLO), 3u);
    emit_read(REG(WPU_S1F_REG_LENHI), 0u);
    emit_read(REG(WPU_S1F_REG_OP), WPU_S1F_OP_SHA256);
    emit_read(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_read(REG(0xEu), 0u);
    emit_read(REG(0xFu), 0u);
    emit_read(REG(WPU_S1F_REG_RES0), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u); /* busy FIFO read = 0 */
    /* Writes while BUSY ignored: must not disturb the digest. */
    emit_write(REG(WPU_S1F_REG_FIFO), 'Z');
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_CRC32);
    emit_write(REG(WPU_S1F_REG_LENLO), 9u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_CLEAR);
    /* Non-DEVSEL reads interleaved: never drive D0..D7. */
    emit_read_none(0x0100u);
    emit_read_none(0x0800u);
#if !WPU_A2PICO2_SLOT1_EXEC_ROM
    emit_read_none(0x0180u);
#endif
    emit_read_none(0x0080u);
    /* Run Core 0 poll+worker until DONE is published. */
    emit_worker_service(4000u);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_DONE);
    /* CTRL readback is last written: the busy-time CLEAR write was
     * ignored as an action but still recorded in last_ctrl. */
    emit_read(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_CLEAR);
    emit_read(REG(WPU_S1F_REG_OP), WPU_S1F_OP_SHA256);
    emit_read(REG(WPU_S1F_REG_LENLO), 3u);
    emit_read(REG(0xEu), 32u);
    emit_read(REG(0xFu), 0u);
    emit_read(REG(WPU_S1F_REG_RES0), SHA256_ABC[0]);
    emit_read(REG(WPU_S1F_REG_RES0 + 1u), SHA256_ABC[1]);
    emit_read(REG(WPU_S1F_REG_RES0 + 2u), SHA256_ABC[2]);
    emit_read(REG(WPU_S1F_REG_RES0 + 3u), SHA256_ABC[3]);
    /* Partial FIFO drain, read a non-FIFO register, continue draining:
     * the cursor advances only after each FIFO reply. */
    for (i = 0u; i < 10u; i++)
        emit_read(REG(WPU_S1F_REG_FIFO), SHA256_ABC[i]);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_DONE);
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    for (i = 10u; i < 32u; i++)
        emit_read(REG(WPU_S1F_REG_FIFO), SHA256_ABC[i]);
    /* Drained FIFO returns 0 and does not rewind. */
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    emit_read(REG(0xEu), 32u);
    run_script();

    CHECK(g_fast.devsel_wr == 11u); /* 3 payload + OP + 2 LEN + START + 4 busy */
    CHECK(g_fast.resets == 1u);
    CHECK(g_devsel_rd == 56u);
    CHECK(g_out_pos == 32u);
    CHECK(g_fifo_next == 0u);
    CHECK(g_fast.out_len == 32u);
    CHECK(g_fast.status == WPU_S1F_STATUS_DONE);
    CHECK(g_active_shadow != g_shadow_idle);
    CHECK(g_active_shadow == g_shadow[0] || g_active_shadow == g_shadow[1]);
    CHECK(g_active_shadow[WPU_S1F_REG_STATUS] == WPU_S1F_STATUS_DONE);
    CHECK(g_active_shadow[0xEu] == 32u);
    CHECK(g_active_shadow[0xFu] == 0u);
    CHECK(g_active_shadow[WPU_S1F_REG_RES0] == SHA256_ABC[0]);
    CHECK(g_diag_stage == 4u);
    CHECK(g_enbl_cycles == g_fast.devsel_wr + g_devsel_rd +
          (WPU_A2PICO2_SLOT1_EXEC_ROM ? 3u : 4u));
}

#if WPU_A2PICO2_SLOT1_EXEC_ROM
static void test_exec_rom_template_and_reset(void)
{
    static const uint8_t fixed[WPU_S1ROM_TEMPLATE_LEN] = {
        0xA9u, WPU_S1ROM_FIXED_A, 0xA2u, WPU_S1ROM_FIXED_X,
        0xA0u, WPU_S1ROM_FIXED_Y, 0x60u
    };
    static const uint8_t next[WPU_S1ROM_TEMPLATE_LEN] = {
        0xA9u, 0xDEu, 0xA2u, 0xADu, 0xA0u, 0xBEu, 0x60u
    };
    unsigned i;

    harness_arm_core1();

    /* Every template byte is served on the cold path; the next address
     * outside the bounded window and a write in the window never drive. */
    reset_script();
    for (i = 0u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        emit_read((uint16_t)(WPU_S1ROM_ENTRY_ADDR + i), fixed[i]);
    emit_read_none((uint16_t)(WPU_S1ROM_LAST_ADDR + 1u));
    emit_write(WPU_S1ROM_ENTRY_ADDR, 0xEAu);
    run_script();
    CHECK(fake_state.putdata_calls == 7u);
    CHECK(g_rom.reads == 7u);
    CHECK(g_rom_rd == 7u);
    CHECK(g_devsel_rd == 0u);
    CHECK(g_devsel_wr == 0u);
    CHECK(g_enbl_cycles == 9u);
    CHECK(wpu_a2pico2_slot1_rom_pinned(&g_rom) == 0);
    CHECK(wpu_a2pico2_slot1_rom_active_generation(&g_rom) == 1u);

    /* Late reply on the cold path is dropped before putdata/read. */
    reset_script();
    emit_drop_enbl_high(WPU_S1ROM_ENTRY_ADDR);
    emit_read(WPU_S1ROM_ENTRY_ADDR, fixed[0]);
    run_script();
    CHECK(g_dropped_late == 1u);
    CHECK(fake_state.putdata_calls == 8u);
    CHECK(g_rom.reads == 8u); /* dropped cycle never touched the snapshot */
    CHECK(wpu_a2pico2_slot1_rom_pinned(&g_rom) == 1);

    /* Publication during a pinned call waits for the active call's RTS. */
    CHECK(wpu_a2pico2_slot1_rom_publish(&g_rom, next, sizeof(next)) == 1);
    CHECK(g_rom.pending_valid == 1u);
    CHECK(wpu_a2pico2_slot1_rom_active_generation(&g_rom) == 1u);
    reset_script();
    for (i = 1u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        emit_read((uint16_t)(WPU_S1ROM_ENTRY_ADDR + i), fixed[i]);
    run_script();
    CHECK(g_rom.pending_valid == 0u);
    CHECK(wpu_a2pico2_slot1_rom_pinned(&g_rom) == 0);
    CHECK(wpu_a2pico2_slot1_rom_active_generation(&g_rom) == 2u);
    CHECK(fake_state.putdata_calls == 14u);

    /* Next call returns the newly committed snapshot. */
    reset_script();
    for (i = 0u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        emit_read((uint16_t)(WPU_S1ROM_ENTRY_ADDR + i), next[i]);
    run_script();
    CHECK(fake_state.putdata_calls == 21u);
    CHECK(g_rom_rd == 21u);

    /* Reset drops a pending snapshot, releases the pin and restores the
     * fixed baseline. */
    reset_script();
    emit_read(WPU_S1ROM_ENTRY_ADDR, fixed[0]);
    run_script();
    CHECK(wpu_a2pico2_slot1_rom_pinned(&g_rom) == 1);
    CHECK(wpu_a2pico2_slot1_rom_publish(&g_rom, next, sizeof(next)) == 1);
    CHECK(g_rom.pending_valid == 1u);
    reset_script();
    emit_reset_pulse();
    /* The cycle latched across the reset edge has the pre-reset epoch
     * and is dropped without driving; the next call starts cleanly. */
    emit_read_none(WPU_S1ROM_ENTRY_ADDR);
    for (i = 0u; i < WPU_S1ROM_TEMPLATE_LEN; i++)
        emit_read((uint16_t)(WPU_S1ROM_ENTRY_ADDR + i), fixed[i]);
    run_script();
    CHECK(wpu_a2pico2_slot1_rom_pinned(&g_rom) == 0);
    CHECK(g_rom.pending_valid == 0u);
    CHECK(g_rom_rd == 7u);
    {
        uint8_t active[WPU_S1ROM_TEMPLATE_LEN];

        wpu_a2pico2_slot1_rom_get_active(&g_rom, active);
        CHECK(memcmp(active, fixed, sizeof(fixed)) == 0);
    }
}
#endif

static void test_reset_abort_before_poll_and_fresh_job(void)
{
    unsigned i;
    static const uint8_t crc_123456789[4] = {0x26, 0x39, 0xf4, 0xcb};

    harness_arm_core1();
    reset_script();
    /* Start SHA-256("abc"), finish the worker result WITHOUT polling. */
    emit_write(REG(WPU_S1F_REG_FIFO), 'a');
    emit_write(REG(WPU_S1F_REG_FIFO), 'b');
    emit_write(REG(WPU_S1F_REG_FIFO), 'c');
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_SHA256);
    emit_write(REG(WPU_S1F_REG_LENLO), 3u);
    emit_write(REG(WPU_S1F_REG_LENHI), 0u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_worker(64u); /* result ready, Core 1 still BUSY/DONE unpublished */
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_BUSY);
    emit_worker(64u);
    run_script();
    CHECK(g_fast.result_gen == g_fast.generation);
    CHECK(g_fast.computing == 1u);

    /* Reset pulse before Core 0 poll. Immediate bus view = reset-idle. */
    reset_script();
    emit_reset_pulse();
    emit_read(REG(WPU_S1F_REG_STATUS), 0u);
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    emit_read(REG(WPU_S1F_REG_ID1), WPU_S1F_ID1);
    emit_read(REG(0xEu), 0u);
    emit_read(REG(0xFu), 0u);
    emit_read(REG(WPU_S1F_REG_RES0), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    /* Core 0 poll after reset must never publish the old digest/DONE. */
    emit_service();
    emit_service();
    emit_read(REG(WPU_S1F_REG_STATUS), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    emit_read(REG(0xEu), 0u);
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    run_script();

    CHECK(g_fast.status == 0u);
    CHECK(g_fast.out_len == 0u);
    CHECK(g_fast.result == 0u);
    CHECK(g_fast.computing == 0u);
    CHECK(g_fast.abort_pending == 0u);
    CHECK(g_armed == 1u);
    CHECK(g_resets == 1u);

    /* Fresh post-reset CRC32("123456789") works through the shadow bank. */
    reset_script();
    emit_write(REG(WPU_S1F_REG_FIFO), '1');
    emit_write(REG(WPU_S1F_REG_FIFO), '2');
    emit_write(REG(WPU_S1F_REG_FIFO), '3');
    emit_write(REG(WPU_S1F_REG_FIFO), '4');
    emit_write(REG(WPU_S1F_REG_FIFO), '5');
    emit_write(REG(WPU_S1F_REG_FIFO), '6');
    emit_write(REG(WPU_S1F_REG_FIFO), '7');
    emit_write(REG(WPU_S1F_REG_FIFO), '8');
    emit_write(REG(WPU_S1F_REG_FIFO), '9');
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_CRC32);
    emit_write(REG(WPU_S1F_REG_LENLO), 9u);
    emit_write(REG(WPU_S1F_REG_LENHI), 0u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_BUSY);
    emit_worker_service(4000u);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_DONE);
    emit_read(REG(0xEu), 4u);
    emit_read(REG(0xFu), 0u);
    for (i = 0u; i < 4u; i++)
        emit_read(REG(WPU_S1F_REG_FIFO), crc_123456789[i]);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    run_script();
    CHECK(g_out_pos == 4u);
    CHECK(g_fast.out_len == 4u);
    CHECK(g_fast.status == WPU_S1F_STATUS_DONE);
    CHECK(g_fast.result == 0xcbf43926u);
    CHECK(g_active_shadow[WPU_S1F_REG_STATUS] == WPU_S1F_STATUS_DONE);
    CHECK(g_active_shadow[0xEu] == 4u);
}

static void test_reset_abort_mid_hash_then_immediate_write(void)
{
    unsigned i;
    static const uint8_t crc_123456789[4] = {0x26, 0x39, 0xf4, 0xcb};

    harness_arm_core1();
    reset_script();
    /* Stage 64 bytes then start SHA-256; advance only 8 bytes. */
    for (i = 0u; i < 64u; i++)
        emit_write(REG(WPU_S1F_REG_FIFO), (uint8_t)('A' + (i % 26u)));
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_SHA256);
    emit_write(REG(WPU_S1F_REG_LENLO), 64u);
    emit_write(REG(WPU_S1F_REG_LENHI), 0u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_worker(8u);
    run_script();
    CHECK(g_fast.w_active == 1u);
    CHECK(g_fast.w_consumed == 8u);

    /* Reset while the worker owns a bank; then write the next job BEFORE
     * any Core 0 poll service (fast_write applies abort_pending). */
    reset_script();
    emit_reset_pulse();
    emit_read(REG(WPU_S1F_REG_STATUS), 0u);
    emit_write(REG(WPU_S1F_REG_FIFO), '1');
    emit_write(REG(WPU_S1F_REG_FIFO), '2');
    emit_write(REG(WPU_S1F_REG_FIFO), '3');
    emit_write(REG(WPU_S1F_REG_FIFO), '4');
    emit_write(REG(WPU_S1F_REG_FIFO), '5');
    emit_write(REG(WPU_S1F_REG_FIFO), '6');
    emit_write(REG(WPU_S1F_REG_FIFO), '7');
    emit_write(REG(WPU_S1F_REG_FIFO), '8');
    emit_write(REG(WPU_S1F_REG_FIFO), '9');
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_CRC32);
    emit_write(REG(WPU_S1F_REG_LENLO), 9u);
    emit_write(REG(WPU_S1F_REG_LENHI), 0u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_BUSY);
    emit_worker_service(4000u);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_DONE);
    emit_read(REG(0xEu), 4u);
    for (i = 0u; i < 4u; i++)
        emit_read(REG(WPU_S1F_REG_FIFO), crc_123456789[i]);
    run_script();

    CHECK(g_fast.status == WPU_S1F_STATUS_DONE);
    CHECK(g_out_pos == 4u);
    CHECK(g_fast.result == 0xcbf43926u);
    CHECK(g_active_shadow[0xEu] == 4u);
    CHECK(g_armed == 1u);
}

static void test_write_wait_timeout_and_reset_cut(void)
{
    unsigned i;
    static const uint8_t crc_123456789[4] = {0x26, 0x39, 0xf4, 0xcb};

    harness_arm_core1();
    reset_script();
    /* Bounded wait expiry: 1024 tight_loop_contents retries, then drop. */
    emit_write_nodata(REG(WPU_S1F_REG_FIFO));
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    run_script();
    CHECK(fake_state.spins >= 1024u);
    CHECK(g_fast.devsel_wr == 0u);
    CHECK(g_devsel_wr == 0u);

    /* Reset while waiting for write data: discard the cut write, clear
     * the stale PIO write IRQ, then pair the next write normally and
     * finish CRC32("123456789") (TEST-01 scenario 3). */
    reset_script();
    reset_on_write_spin = 1;
    fake_state.pio_irq_pending = 1u << 1u;
    emit_write_nodata(REG(WPU_S1F_REG_FIFO));
    emit_read(REG(WPU_S1F_REG_STATUS), 0u);
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    for (i = 0u; i < 9u; i++)
        emit_write(REG(WPU_S1F_REG_FIFO), (uint8_t)('1' + i));
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_CRC32);
    emit_write(REG(WPU_S1F_REG_LENLO), 9u);
    emit_write(REG(WPU_S1F_REG_LENHI), 0u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_worker_service(4000u);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_DONE);
    emit_read(REG(0xEu), 4u);
    for (i = 0u; i < 4u; i++)
        emit_read(REG(WPU_S1F_REG_FIFO), crc_123456789[i]);
    run_script();
    CHECK(fake_state.pio_irq_clear_calls >= 1u);
    CHECK((fake_state.pio_irq_cleared & (1u << 1u)) != 0u);
    CHECK((fake_state.pio_irq_pending & (1u << 1u)) == 0u);
    CHECK(g_devsel_wr == 13u); /* 9 payload + OP + 2 LEN + START */
    CHECK(g_fast.devsel_wr == 13u);
    CHECK(g_fast.status == WPU_S1F_STATUS_DONE);
    CHECK(g_fast.result == 0xcbf43926u);
    CHECK(g_active_shadow[0xEu] == 4u);
    CHECK(g_armed == 1u);
}

static void test_reset_handler_led_and_shadow(void)
{
    unsigned i;

    harness_arm_core1();

    /* Establish DONE + stage > 0, then assert reset: shadow goes back to
     * the pristine bank 0 view and LED turns off. */
    wpu_core0_step();
    reset_script();
    emit_write(REG(WPU_S1F_REG_FIFO), 'a');
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_CRC32);
    emit_write(REG(WPU_S1F_REG_LENLO), 1u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_worker_service(4000u);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_DONE);
    run_script();
    CHECK(g_diag_stage == 4u);

    reset_script();
    emit_reset_low();
    run_script();
    CHECK(g_armed == 0u);
    CHECK(g_sm_enabled == 0u);
    CHECK(g_diag_stage == 0u);
    CHECK(g_resets == 1u);
    CHECK(g_epoch == 2u);
    CHECK(g_active_shadow == g_shadow_idle);
    CHECK(fake_state.sm_enabled_pio0 == 0u);
    CHECK(fake_state.sm_disable_calls == 1u);
    CHECK((fake_state.pindirs & (0xFFu << WPU_A2P2_GPIO_DATA)) == 0u);
    for (i = 0u; i < 16u; i++)
        CHECK(g_active_shadow[i] ==
              (i == 0u ? WPU_S1F_ID0
               : i == 1u ? WPU_S1F_ID1
               : i == 2u ? WPU_S1F_SLOT
               : i == 3u ? wpu_a2pico2_slot1_fast_caps() : 0u));
    wpu_led_tick(0u);
    LED_CHECK(fake_state.out_level[28] == 0);
    CHECK(g_led_state == 0);

    /* Release: upstream a2_reset re-inits/enables all 3 SMs and calls
     * wpu_reset_handler(false); stage 0 -> solid LED ON. */
    reset_script();
    emit_reset_rise();
    run_script();
    CHECK(g_armed == 1u);
    CHECK(g_sm_enabled == 1u);
    CHECK(fake_state.sm_enabled_pio0 == 0x7u);
    CHECK(fake_state.pio_sm_init_calls == 6u);
    CHECK(g_epoch == 3u);
    CHECK(g_resets == 1u);
    CHECK(g_diag_stage == 0u);
    wpu_led_tick(0u);
    LED_CHECK(fake_state.out_level[28] == 1);
}

static void test_heartbeat_cadence_while_worker_busy(void)
{
    harness_arm_core1();
    g_armed = 1u;
    g_fast.computing = 1u;
    g_heartbeat_printed = 0;
    g_last_heartbeat_ms = 0u;
    wpu_heartbeat_armed_tick(0u);
    CHECK(g_heartbeat_printed == 1);
    CHECK(g_last_heartbeat_ms == 0u);
    wpu_heartbeat_armed_tick(4999u);
    CHECK(g_last_heartbeat_ms == 0u);
    wpu_heartbeat_armed_tick(5000u);
    CHECK(g_last_heartbeat_ms == 5000u);
    CHECK(g_fast.computing == 1u);
    g_fast.computing = 0u;
}

static void test_armed_lite_package_gate(void)
{
    int jumped;
    unsigned i;

    g_test_use_unprobed = 0;
    fake_state_reset();
    reset_prod_globals();
    fake_sysinfo.package_sel = 1u;
    install_hooks();
    reset_script();
    fake_state.sleep_hook = test_sleep_hook;
    jumped = setjmp(fake_state.done);
    if (jumped == 0)
        wpu_fw_main();

    CHECK(jumped != 0);
    CHECK(wpu_a2pico2_is_lite_package(fake_sysinfo.package_sel) == 1);
    CHECK(wpu_a2pico2_slot1_supported(fake_sysinfo.package_sel,
                                      PICO_RP2350A) == 0);
    CHECK(wpu_bus_safe_locked(&g_safe) == 0);
    CHECK(g_armed == 0u);
    CHECK(g_sm_enabled == 0u);
    CHECK(fake_state.core1_launch_calls == 0u);
    CHECK(fake_state.clock_set_calls == 0u);
    CHECK(fake_state.adc_init_calls == 0u);
    CHECK(fake_state.flash_cmd_calls == 0u);
    CHECK(fake_state.pio_prog_added == 0u);
    CHECK(fake_state.pio_gpio_init_calls == 0u);
    CHECK(fake_state.pio_sm_init_calls == 0u);
    CHECK(fake_state.sm_claim_pio0 == 0u);
    CHECK(fake_state.sm_enabled_pio0 == 0u);
    CHECK(fake_state.gpio_init_calls == 0u);
    CHECK(fake_state.gpio_set_function_calls == 0u);
    CHECK(fake_state.gpio_put_calls == 0u);
    CHECK(fake_state.gpio_set_dir_calls == 0u);
    CHECK(fake_state.gpio_set_drive_calls == 0u);
    CHECK(fake_state.gpio_set_hyst_calls == 0u);
    for (i = 0u; i < 48u; i++) {
        CHECK(fake_state.func[i] == -1);
        CHECK(fake_state.dir[i] == -1);
    }
    fake_sysinfo.package_sel = 0u;
}

/* FW-02 delayed-reply guard and TEST-01 scenario 1 read-SM simulator:
 * ENBL already high, a newer address cycle in SM_ADDR RX FIFO, or an
 * epoch change (TEST-01 scenario 2 reset race) must drop the reply
 * before txf[SM_READ] is written; the vendored read SM then never
 * drives D0..D7. */
static void test_delayed_reply_guard_and_read_sm(void)
{
    /* ENBL already high at the reply guard. */
    harness_arm_core1();
    sim_reset_state();
    fake_pio0.txf[1] = 0xA5u;
    fake_sio_hw.gpio_in = 1u << WPU_A2P2_GPIO_ENBL;
    reset_script();
    emit_drop_enbl_high(REG(WPU_S1F_REG_ID0));
    run_script();
    CHECK(fake_state.putdata_calls == 0u);
    CHECK(fake_pio0.txf[1] == 0xA5u);
    CHECK(g_dropped_late == 1u);
    CHECK(g_enbl_cycles == 1u);
    CHECK(g_devsel_rd == 1u);
    CHECK(g_diag_stage == 2u);
    sim_read_run(8u);
    CHECK(sim_drives == 0u);
    CHECK(sim_fifo_count == 0u);
    CHECK((fake_state.pindirs & SIM_DATA_MASK) == 0u);

    /* Positive control: ENBL low reply reaches the read SM and drives. */
    harness_arm_core1();
    sim_reset_state();
    sim_capture = 1;
    fake_sio_hw.gpio_in = 0u;
    reset_script();
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    run_script();
    CHECK(fake_state.putdata_calls == 1u);
    CHECK(fake_pio0.txf[1] == WPU_S1F_ID0);
    CHECK(sim_fifo_count == 1u);
    sim_read_run(3u);
    CHECK(sim_drives == 1u);
    CHECK((fake_state.pindirs & SIM_DATA_MASK) == SIM_DATA_MASK);
    fake_sio_hw.gpio_in |= 1u << WPU_A2P2_GPIO_ENBL;
    sim_read_run(2u);
    CHECK((fake_state.pindirs & SIM_DATA_MASK) == 0u);

    /* Newer address cycle already in SM_ADDR RX FIFO (RXEMPTY clear). */
    harness_arm_core1();
    fake_pio0.txf[1] = 0x5Au;
    reset_script();
    emit_drop_fstat_nonempty(REG(WPU_S1F_REG_ID0));
    run_script();
    CHECK(fake_state.putdata_calls == 0u);
    CHECK(fake_pio0.txf[1] == 0x5Au);
    CHECK(g_dropped_late == 1u);
    CHECK(g_enbl_cycles == 1u);
    CHECK(g_devsel_rd == 1u);
    CHECK(g_diag_stage == 2u);

    /* Reset between snapshot/dequeue and the reply guard (epoch change). */
    harness_arm_core1();
    fake_pio0.txf[1] = 0x3Cu;
    reset_script();
    emit_drop_epoch(REG(WPU_S1F_REG_ID0));
    run_script();
    CHECK(fake_state.putdata_calls == 0u);
    CHECK(fake_pio0.txf[1] == 0x3Cu);
    CHECK(g_dropped_late == 1u);
    CHECK(g_enbl_cycles == 1u);
    CHECK(g_devsel_rd == 1u);
    CHECK(g_diag_stage == 0u);
    CHECK(g_epoch == 3u);
    CHECK(g_resets == 1u);
    CHECK(g_armed == 1u);
    CHECK(g_sm_enabled == 1u);
    CHECK(fake_state.sm_enabled_pio0 == 0x7u);
    CHECK(g_active_shadow == g_shadow_idle);
}

/* TEST-01 scenario 5: GPIO_RESET low at startup keeps the bus unarmed
 * (no pio_sm_init/SM enable) until the first rising edge. */
static void test_boot_in_reset_stays_unarmed_until_rise(void)
{
    fake_state_reset();
    reset_prod_globals();
    install_hooks();
    reset_script();
    fake_state.reset_level = 0;
    wpu_led_init();
    fake_state.clock_khz = 0u;
    fake_state.clock_set_calls = 0u;
    a2pico_init(wpu_slot1_board);
    CHECK(fake_state.core1_launch_calls == 1u);
    CHECK(fake_state.sm_enabled_pio0 == 0u);
    CHECK(fake_state.pio_sm_init_calls == 0u);
    CHECK(g_armed == 0u);
    reset_script();
    emit_expect_unarmed();
    emit_reset_rise(); /* first rising edge arms the bus */
    /* A cycle latched while the pre-rise epoch snapshot was live must
     * be dropped; the next cycle after the rise is served. */
    emit_read_none(REG(WPU_S1F_REG_ID0));
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    if (setjmp(fake_state.done) == 0)
        fake_state.core1_entry();
    CHECK(script_ended == 1);
    CHECK(pending_read == 0);
    CHECK(pending_none == 0);
    CHECK(g_armed == 1u);
    CHECK(g_sm_enabled == 1u);
    CHECK(fake_state.sm_enabled_pio0 == 0x7u);
    CHECK(fake_state.pio_sm_init_calls == 3u);
    CHECK(fake_state.putdata_calls == 1u);
    CHECK(g_dropped_late == 1u);
    CHECK(g_epoch == 1u);
    CHECK(g_resets == 0u);
    CHECK(g_devsel_rd == 2u);
}

/* TEST-01 scenario 4: one coalesced FALL|RISE reset IRQ.  Upstream
 * a2_reset() tests FALL first, so the fall/reset path wins and keeps
 * the bus released until a subsequent real low->high release pulse. */
static void test_coalesced_fall_rise_reset_pulse(void)
{
    unsigned epoch_before, resets_before, sm_init_before;

    harness_arm_core1();
    epoch_before = g_epoch;
    resets_before = g_resets;
    sm_init_before = fake_state.pio_sm_init_calls;
    reset_script();
    emit_reset_coalesced();
    run_script();
    CHECK(g_armed == 0u);
    CHECK(g_sm_enabled == 0u);
    CHECK(fake_state.sm_enabled_pio0 == 0u);
    CHECK((fake_state.pindirs & SIM_DATA_MASK) == 0u);
    CHECK(g_epoch == epoch_before + 1u);
    CHECK(g_resets == resets_before + 1u);
    CHECK(g_active_shadow == g_shadow_idle);
    CHECK(fake_state.pio_sm_init_calls == sm_init_before);
    CHECK(fake_state.sm_disable_calls >= 1u);
    CHECK((fake_state.pio_irq_cleared & (1u << 1u)) != 0u);

    /* Subsequent low->high release re-inits and re-arms all 3 SMs. */
    reset_script();
    emit_reset_low();
    emit_reset_rise();
    /* One stale-epoch snapshot cycle is dropped, then service resumes. */
    emit_read_none(REG(WPU_S1F_REG_ID0));
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    run_script();
    CHECK(g_armed == 1u);
    CHECK(g_sm_enabled == 1u);
    CHECK(fake_state.sm_enabled_pio0 == 0x7u);
    CHECK(fake_state.pio_sm_init_calls == sm_init_before + 3u);
    CHECK(fake_state.putdata_calls == 1u);
    CHECK(g_dropped_late == 1u);
    CHECK(g_resets == resets_before + 2u);
}

/* TEST-01 scenario 6: CTRL RESET during BUSY clears scalar control state
 * and aborts the job, but must never erase or mutate the staged input
 * bank. */
static void test_ctrl_reset_during_busy_preserves_bank(void)
{
    harness_arm_core1();
    reset_script();
    emit_write(REG(WPU_S1F_REG_FIFO), 'a');
    emit_write(REG(WPU_S1F_REG_FIFO), 'b');
    emit_write(REG(WPU_S1F_REG_FIFO), 'c');
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_SHA256);
    emit_write(REG(WPU_S1F_REG_LENLO), 3u);
    emit_write(REG(WPU_S1F_REG_LENHI), 0u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_BUSY);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_RESET);
    emit_read(REG(WPU_S1F_REG_STATUS), 0u);
    emit_read(REG(WPU_S1F_REG_LENLO), 0u);
    emit_read(REG(WPU_S1F_REG_LENHI), 0u);
    emit_read(REG(0xEu), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    emit_worker(64u);
    emit_service();
    emit_read(REG(WPU_S1F_REG_STATUS), 0u);
    emit_read(REG(0xEu), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    run_script();

    CHECK(g_fast.in_buf[0][0] == 'a');
    CHECK(g_fast.in_buf[0][1] == 'b');
    CHECK(g_fast.in_buf[0][2] == 'c');
    CHECK(g_fast.in_staged == 0u);
    CHECK(g_fast.in_len == 0u);
    CHECK(wpu_a2pico2_slot1_fast_busy(&g_fast) == 0);
    CHECK(g_fast.status == 0u);
    CHECK(g_fast.out_len == 0u);
    CHECK(g_fast.result == 0u);
    CHECK(g_fast.resets >= 2u);
}

/* FW-03: draining the FIFO completely (g_out_pos == out_len) and then
 * writing OP/LENLO must NOT rewind the cursor or replay stale bytes. */
static void test_fifo_cursor_not_rewound_by_write(void)
{
    static const uint8_t crc_123456789[4] = {0x26, 0x39, 0xf4, 0xcb};
    unsigned i;

    harness_arm_core1();
    reset_script();
    for (i = 0u; i < 9u; i++)
        emit_write(REG(WPU_S1F_REG_FIFO), (uint8_t)('1' + i));
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_CRC32);
    emit_write(REG(WPU_S1F_REG_LENLO), 9u);
    emit_write(REG(WPU_S1F_REG_LENHI), 0u);
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_worker_service(4000u);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_DONE);
    emit_read(REG(0xEu), 4u);
    emit_read(REG(0xFu), 0u);
    for (i = 0u; i < 4u; i++)
        emit_read(REG(WPU_S1F_REG_FIFO), crc_123456789[i]);
    /* Drained: g_out_pos == out_len == 4.  Writes must not rewind it. */
    emit_write(REG(WPU_S1F_REG_OP), WPU_S1F_OP_SHA256);
    emit_read(REG(WPU_S1F_REG_OP), WPU_S1F_OP_SHA256);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    emit_write(REG(WPU_S1F_REG_LENLO), 7u);
    emit_read(REG(WPU_S1F_REG_LENLO), 7u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    run_script();

    CHECK(g_out_pos == 4u);
    CHECK(g_fifo_next == 0u);
    CHECK(g_fast.out_len == 4u);
    CHECK(g_fast.status == WPU_S1F_STATUS_DONE);
    CHECK(g_fast.result == 0xcbf43926u);
}

static void wr32le_t(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void wr16le_t(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

/* --- A2-4112: dynamic-runtime rt_out (> 32 B) FIFO drain -------------- */
#include "../../wpu-runtime/include/wpu_mod.h"
#define T_RT_ID 0xB112u
#define T_VAR_I 4092u
#define T_VAR_N 4088u
static uint8_t t_code[160];
static unsigned t_clen;
static void t_op(uint8_t o) { t_code[t_clen++] = o; }
static void t_push(uint32_t v)
{
    t_op(WPU_OP_PUSH);
    t_code[t_clen++] = (uint8_t)v; t_code[t_clen++] = (uint8_t)(v >> 8);
    t_code[t_clen++] = (uint8_t)(v >> 16); t_code[t_clen++] = (uint8_t)(v >> 24);
}
static void t_jmp(uint8_t o, uint32_t at) { t_push(at); t_code[t_clen - 5] = o; }
static uint8_t t_pat(unsigned i) { return (uint8_t)(i * 7u + 3u); }

/* Module: N = le16(input[0..1]); out[i] = i*7+3 for i < N; RET N with
 * CAP_OUT_LEN (published length = N). */
static uint16_t t_build_mod(uint8_t *img)
{
    unsigned loop, done_fix, back_fix, i;
    uint32_t crc;
    t_clen = 0;
    t_push(0); t_op(WPU_OP_LOAD8);
    t_push(1); t_op(WPU_OP_LOAD8); t_push(8); t_op(WPU_OP_SHL); t_op(WPU_OP_OR);
    t_push(T_VAR_N); t_op(WPU_OP_STORE32);
    t_push(0); t_push(T_VAR_I); t_op(WPU_OP_STORE32);
    loop = t_clen;
    t_push(T_VAR_I); t_op(WPU_OP_LOAD32); t_push(T_VAR_N); t_op(WPU_OP_LOAD32);
    t_op(WPU_OP_EQ);
    done_fix = t_clen; t_jmp(WPU_OP_JNZ, 0);
    t_push(T_VAR_I); t_op(WPU_OP_LOAD32); t_push(7); t_op(WPU_OP_MUL);
    t_push(3); t_op(WPU_OP_ADD);
    t_push(T_VAR_I); t_op(WPU_OP_LOAD32); t_op(WPU_OP_STORE8);
    t_push(T_VAR_I); t_op(WPU_OP_LOAD32); t_push(1); t_op(WPU_OP_ADD);
    t_push(T_VAR_I); t_op(WPU_OP_STORE32);
    back_fix = t_clen; t_jmp(WPU_OP_JMP, loop);
    (void)back_fix;
    i = t_clen; /* done: */
    t_code[done_fix + 1] = (uint8_t)i; t_code[done_fix + 2] = (uint8_t)(i >> 8);
    t_push(T_VAR_N); t_op(WPU_OP_LOAD32); t_op(WPU_OP_RET);
    memset(img, 0, 48 + 8);
    wr32le_t(img + 0, WPU_MAGIC);
    img[4] = 1; img[6] = 48;
    wr32le_t(img + 8, T_RT_ID);
    wr32le_t(img + 12, t_clen);
    wr32le_t(img + 16, 4096u);
    wr32le_t(img + 20, 8u);
    wr32le_t(img + 24, 200000u);
    wr32le_t(img + 28, WPU_CAP_OUT_LEN | WPU_CAP_INPUT_LEN);
    crc = wpu_crc32(t_code, t_clen);
    wr32le_t(img + 36, crc);
    wr32le_t(img + 40, 1u);
    wr32le_t(img + 48, WPU_HOST_INPUT_LEN);
    wr32le_t(img + 52, WPU_CAP_INPUT_LEN);
    memcpy(img + 56, t_code, t_clen);
    return (uint16_t)(56u + t_clen);
}

/* Stage one Slot-1 command over the real bus path and run Core 0. */
static void t_cmd(uint8_t op, const uint8_t *p, uint16_t n)
{
    unsigned i;
    reset_script();
    for (i = 0; i < n; i++)
        emit_write(REG(WPU_S1F_REG_FIFO), p[i]);
    emit_write(REG(WPU_S1F_REG_OP), op);
    emit_write(REG(WPU_S1F_REG_LENLO), (uint8_t)n);
    emit_write(REG(WPU_S1F_REG_LENHI), (uint8_t)(n >> 8));
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_START);
    emit_worker_service(400000u);
    emit_read(REG(WPU_S1F_REG_STATUS), WPU_S1F_STATUS_DONE);
    run_script();
}

static void t_load(void)
{
    uint8_t img[256], hdr[6];
    uint16_t len = t_build_mod(img);
    CHECK(wpu_verify(img, len) == WPU_OK);
    wr32le_t(hdr, T_RT_ID); hdr[4] = (uint8_t)len; hdr[5] = (uint8_t)(len >> 8);
    t_cmd(WPU_S1F_OP_RT_LOAD_BEGIN, hdr, 6);
    t_cmd(WPU_S1F_OP_RT_LOAD_CHUNK, img, len);
    t_cmd(WPU_S1F_OP_RT_LOAD_END, NULL, 0);
}

/* RT_EXEC producing n bytes; returns after DONE (nothing drained). */
static void t_exec(uint16_t n)
{
    uint8_t pl[10];
    wr32le_t(pl, T_RT_ID);
    pl[4] = (uint8_t)n; pl[5] = (uint8_t)(n >> 8); pl[6] = 0; pl[7] = 0;
    pl[8] = (uint8_t)n; pl[9] = (uint8_t)(n >> 8);
    t_cmd(WPU_S1F_OP_RT_EXEC, pl, 10);
}

/* Drain [from, to) over the real Core-1 read path in script-sized runs. */
static void t_drain(uint16_t n, unsigned from, unsigned to)
{
    unsigned i = from;
    while (i < to) {
        unsigned k = 0;
        reset_script();
        if (i == from) {
            emit_read(REG(0xEu), (uint8_t)n);
            emit_read(REG(0xFu), (uint8_t)(n >> 8));
        }
        while (i < to && k < 400u) {
            emit_read(REG(WPU_S1F_REG_FIFO), i < n ? t_pat(i) : 0u);
            i++; k++;
        }
        run_script();
    }
}

static void test_rt_out_large_fifo_drain(void)
{
    static const uint16_t sizes[] = {32u, 256u, 512u, 33u, 4u};
    unsigned k, i;
    int before;

    harness_arm_core1();
    t_load();
    for (k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
        before = failures;
        t_exec(sizes[k]);
        CHECK(g_fast.rt_out_active == 1u);
        CHECK(g_fast.out_len == sizes[k]);
        t_drain(sizes[k], 0u, sizes[k] + 2u); /* + drained reads return 0 */
        CHECK(g_out_pos == sizes[k]);
        CHECK(g_fifo_next == 0u);
        if (failures != before)
            fprintf(stderr, "A2-4112: rt_out drain of %u bytes failed\n", sizes[k]);
    }

    /* Back-to-back: 256 B rt_out, then SHA-256 "abc" (out_buf, 32 B). */
    t_exec(256u);
    t_drain(256u, 0u, 256u);
    t_cmd(WPU_S1F_OP_SHA256, (const uint8_t *)"abc", 3);
    CHECK(g_fast.rt_out_active == 0u);
    reset_script();
    emit_read(REG(0xEu), 32u);
    for (i = 0; i < 32u; i++)
        emit_read(REG(WPU_S1F_REG_FIFO), SHA256_ABC[i]);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    run_script();
    /* ...and rt_out again after the digest. */
    t_exec(300u);
    t_drain(300u, 0u, 300u);

    /* Reset mid-drain (CTRL.RESET): FIFO empties, no stale bytes; then a
     * fresh exec drains correctly from byte 0. */
    t_exec(256u);
    t_drain(256u, 0u, 100u);
    reset_script();
    emit_write(REG(WPU_S1F_REG_CTRL), WPU_S1F_CTRL_RESET);
    emit_service();
    emit_read(REG(0xEu), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    run_script();
    CHECK(g_out_pos == 0u && g_fifo_next == 0u);
    t_load(); /* CTRL.RESET drops loaded modules */
    t_exec(256u);
    t_drain(256u, 0u, 256u);

    /* Bus RESET pulse mid-drain: reset-idle shadow, cursor cleared. */
    t_exec(512u);
    t_drain(512u, 0u, 200u);
    reset_script();
    emit_reset_pulse();
    emit_read(REG(WPU_S1F_REG_FIFO), 0u);
    emit_read(REG(0xEu), 0u);
    run_script();
    CHECK(g_out_pos == 0u && g_fifo_next == 0u);
}

/* TEST-01 (A2-4299): exercise the real main_a2pico2_slot1.c wrapper FIFO
 * drain path for GFX_INFO and a multi-kilobyte GFX_FLUSH_HGR output. */
static void t_gfx_drain(uint16_t n, const uint8_t *exp)
{
    unsigned i = 0u, k;
    int first = 1;
    unsigned total = (unsigned)n + 2u;

    while (i < total) {
        unsigned end = i + 400u;
        if (end > total)
            end = total;
        reset_script();
        if (first) {
            emit_read(REG(0xEu), (uint8_t)n);
            emit_read(REG(0xFu), (uint8_t)(n >> 8));
            first = 0;
        }
        for (k = i; k < end; k++)
            emit_read(REG(WPU_S1F_REG_FIFO),
                      k < (unsigned)n ? exp[k] : 0u);
        run_script();
        i = end;
    }
}

static void test_gfx_wrapper_fifo_drain(void)
{
    uint8_t info[WPU_GFX_INFO_BYTES];
    uint8_t p[16];
    const uint8_t *exp;
    const uint16_t flush_len = 8452u;
    uint32_t handle, res;
    uint16_t n = 0;

    memset(info, 0, sizeof info);
    wr32le_t(info + WPU_GFX_INFO_OFF_SIGNATURE, WPU_GFX_INFO_SIGNATURE);
    wr32le_t(info + WPU_GFX_INFO_OFF_ABI, WPU_GFX_ABI_V1);
    wr16le_t(info + 8, WPU_GFX_W);
    wr16le_t(info + 10, WPU_GFX_H);
    wr16le_t(info + 12, WPU_GFX_HGR_BYTES);
    info[WPU_GFX_INFO_OFF_HGR_PAGES] = WPU_GFX_HGR_PAGES;
    info[WPU_GFX_INFO_OFF_SPAN_GAP] = WPU_GFX_SPAN_MERGE_GAP;
    info[WPU_GFX_INFO_OFF_WHOLE_ROW] = 0u;
    info[WPU_GFX_INFO_OFF_FLAGS] =
        (uint8_t)(WPU_GFX_INFO_FLAG_HGR | WPU_GFX_INFO_FLAG_DUAL_N2 |
                  WPU_GFX_INFO_FLAG_ZBUF16 |
                  WPU_GFX_INFO_FLAG_GAP4_DEFAULT |
                  WPU_GFX_INFO_FLAG_MAZE |
                  WPU_GFX_INFO_FLAG_CUSTOM_MESH |
                  WPU_GFX_INFO_FLAG_PG_STREAM);
    wr16le_t(info + 18, WPU_GFX_MAX_SLOTS);
    wr16le_t(info + 20, WPU_GFX_MAX_MESH_VERTS);
    wr16le_t(info + 22, WPU_GFX_MAX_MESH_TRIS);
    wr16le_t(info + 24, WPU_GFX_MAX_TEXELS);
    wr16le_t(info + 26, 16u);
    wr32le_t(info + WPU_GFX_INFO_OFF_MAX_SPAN, WPU_GFX_SLOT1_OUT_MAX);

    harness_arm_core1();

    /* 32 B GFX_INFO through the wrapper output cursor. */
    t_cmd(WPU_S1F_OP_GFX_INFO, NULL, 0u);
    CHECK(g_fast.gfx_out_active == 1u);
    CHECK(g_fast.out_len == WPU_GFX_INFO_BYTES);
    CHECK(g_out_pos == 0u);
    CHECK(g_active_shadow[0xEu] == WPU_GFX_INFO_BYTES);
    CHECK(g_active_shadow[0xFu] == 0u);
    CHECK(g_fifo_next == info[0]);
    t_gfx_drain(WPU_GFX_INFO_BYTES, info);
    CHECK(g_out_pos == WPU_GFX_INFO_BYTES);
    CHECK(g_fifo_next == 0u);

    /* Multi-kilobyte canonical full-resync FLUSH_HGR (192 logical rows:
     * 7680 B payload + 192 * 4 B headers + 4 B EOF sentinel = 8452 B)
     * drained byte-exact through the wrapper. */
    wr32le_t(p, 77u);
    p[4] = WPU_GFX_MESH_TORUS32;
    p[5] = 0u; p[6] = 0u; p[7] = 0u;
    t_cmd(WPU_S1F_OP_GFX_MESH_BUILTIN, p, 8u);
    handle = g_fast.result;
    CHECK(handle != 0u);
    p[0] = 0u; p[1] = 0u;
    t_cmd(WPU_S1F_OP_GFX_BEGIN_FRAME, p, 2u);
    wr32le_t(p, 77u);
    wr32le_t(p + 4, handle);
    p[8] = 11u; p[9] = 22u; p[10] = 33u; p[11] = 9u;
    t_cmd(WPU_S1F_OP_GFX_DRAW_WIRE, p, 12u);
    p[0] = 0u; p[1] = 4u; p[2] = 0u; p[3] = 0u;
    t_cmd(WPU_S1F_OP_GFX_FLUSH_HGR, p, 4u);
    res = g_fast.result;
    CHECK(res == flush_len);
    CHECK(g_fast.gfx_out_active == 1u);
    CHECK(g_fast.out_len == flush_len);
    CHECK(g_out_pos == 0u);
    CHECK(g_active_shadow[0xEu] == (uint8_t)flush_len);
    CHECK(g_active_shadow[0xFu] == (uint8_t)(flush_len >> 8));
    exp = g_fast.gfx_out;
    CHECK(exp != NULL);
    if (exp != NULL) {
        /* Canonical full-resync wire shape: first row header (row 0,
         * off 0, len 40); last row header (logical row 191 = 0xBF 0x00,
         * off 0, len 40) followed by 4-byte EOF {FF,FF,00,00}. */
        CHECK(exp[0] == 0u && exp[1] == 0u && exp[2] == 0u && exp[3] == 40u);
        CHECK(exp[flush_len - 48u] == 0xBFu &&
              exp[flush_len - 47u] == 0u &&
              exp[flush_len - 46u] == 0u && exp[flush_len - 45u] == 40u);
        CHECK(exp[flush_len - 4u] == 0xFFu &&
              exp[flush_len - 3u] == 0xFFu &&
              exp[flush_len - 2u] == 0u && exp[flush_len - 1u] == 0u);
        t_gfx_drain(flush_len, exp);
    }
    CHECK(g_out_pos == flush_len);
    CHECK(g_fifo_next == 0u);
    CHECK(g_fast.out_len == flush_len);
    CHECK(g_fast.gfx_out_active == 1u);
    (void)n;
}

#if WPU_SLOT1_ACTIVITY_LED
static void test_activity_led_option_a(void)
{
    harness_arm_core1();
    /* Armed, no activity yet: LED OFF. */
    wpu_led_tick(0u);
    CHECK(fake_state.out_level[28] == 0);
    /* Bus activity (ENBL cycle): LED ON. */
    reset_script();
    emit_read(REG(WPU_S1F_REG_ID0), WPU_S1F_ID0);
    run_script();
    CHECK(g_enbl_cycles > 0u);
    wpu_led_tick(0u);
    CHECK(fake_state.out_level[28] == 1);
    /* Unarmed: LED OFF. */
    reset_script();
    emit_reset_low();
    run_script();
    CHECK(g_armed == 0u);
    wpu_led_tick(0u);
    CHECK(fake_state.out_level[28] == 0);
}
#endif

int main(void)
{
    test_armed_main_unprobed_gate_and_init();
    test_armed_lite_package_gate();
    test_shadow_reads_nondevsel_and_diag();
#if WPU_A2PICO2_SLOT1_EXEC_ROM
    test_exec_rom_template_and_reset();
#endif
    test_shadow_write_sha_transaction_and_fifo_drain();
    test_fifo_cursor_not_rewound_by_write();
    test_reset_abort_before_poll_and_fresh_job();
    test_reset_abort_mid_hash_then_immediate_write();
    test_write_wait_timeout_and_reset_cut();
    test_delayed_reply_guard_and_read_sm();
    test_boot_in_reset_stays_unarmed_until_rise();
    test_coalesced_fall_rise_reset_pulse();
    test_ctrl_reset_during_busy_preserves_bank();
    test_reset_handler_led_and_shadow();
    test_heartbeat_cadence_while_worker_busy();
    test_rt_out_large_fifo_drain();
    test_gfx_wrapper_fifo_drain();
#if WPU_SLOT1_ACTIVITY_LED
    test_activity_led_option_a();
#endif
    printf("test_wpu_a2pico2_slot1_fw_armed: %d checks, %d failures\n",
           checks, failures);
    return failures == 0 ? 0 : 1;
}
