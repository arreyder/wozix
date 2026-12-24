/* test_wpu_a2pico2_slot1_fw_armed.c - run the real Slot-1 Core 1
 * wrapper with WPU_A2PICO2_SLOT1_ARMED=1 against the fake Pico SDK.
 * HOST only; PIO electrical timing is not modelled.
 *
 * Covers A2-3630 EVID-01 (armed path previously compiled only):
 *   - armed descriptor locks the bus-safe gate and muxes D0..D7 to PIO0;
 *   - full guest START/BUSY/STATUS/drain transaction through DEVSEL
 *     cycles with Core 0 worker stepped separately;
 *   - STATUS/ID DEVSEL reads are served while BUSY, with a bound on
 *     the number of Core 1 idle poll turns between request and reply;
 *   - writes and IOSEL/IOSTROBE reads never queue a D0..D7 reply;
 *   - GPIO reset during BUSY and the IRQ-01 abort between the last
 *     input byte and publication never publish DONE;
 *   - CTRL RESET during BUSY clears control state without erasing the
 *     staged input bank.
 * The scripted Core 0 calls mirror main()'s worker loop; each guest
 * DEVSEL cycle is presented one at a time so the wrapper's bus loop
 * must service it without any inline hashing. */
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fake_pico.h"
#include "wpu_a2pico2_slot1.h"
#include "wpu_a2pico2_slot1_fast.h"

#define main wpu_fw_main
#include "../pico/main_a2pico2_slot1.c"
#undef main

#define SM_ADDR  0
#define SM_READ  1
#define SM_WRITE 2
#define FIFO 8
#define ALL_SMS 0x7u
#define CYCLE(addr, rw) ((uint32_t)(addr) | ((rw) ? WPU_A2P2_RW_BIT : 0u))

struct fake_sysinfo fake_sysinfo;
fake_busctrl_t fake_busctrl;

static struct {
    int func[32];
    uint32_t pindirs, sm_on, pio_irq, pending;
    uint32_t fifo[3][FIFO];
    unsigned n[3];
    int reset_level, masked, in_irq, cb_on;
    gpio_irq_callback_t cb;
    int drive[32];
    int hyst[32];
    int led_level, led_out;
    unsigned led_puts;
    unsigned spins;
    void (*spin)(unsigned n);
    jmp_buf done;
    int enbl;
} f;

static jmp_buf main_done;
static int main_sleep_exit;

/* --- scripted bus cycles / Core 0 ------------------------------------- */
enum op_kind {
    OP_WRITE,
    OP_READ,
    OP_READ_NONE,
    OP_WORKER,
    OP_WORKER_ABORT,
    OP_RESET_PULSE,
    OP_RESET_LOW,
    OP_END
};

typedef struct {
    enum op_kind kind;
    uint16_t addr;
    uint8_t val;
    uint8_t expect;
    uint16_t budget;
} ScriptOp;

static const ScriptOp *script_ops;
static unsigned script_len, script_pc;
static int pending_read;
static uint8_t pending_expect;
static unsigned push_spin;
static unsigned max_read_latency;
static int checks, failures;

#define CHECK(x) do { checks++; if (!(x)) { failures++; \
    printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* --- fake SDK ---------------------------------------------------------- */
static void deliver(void)
{
    while (f.pending && f.cb_on && !f.masked && !f.in_irq) {
        uint32_t ev = f.pending;
        f.pending = 0;
        f.in_irq = 1;
        f.cb(WPU_A2P2_GPIO_RESET, ev);
        f.in_irq = 0;
    }
}

static void set_reset(int level)
{
    if (level != f.reset_level)
        f.pending |= level ? GPIO_IRQ_EDGE_RISE : GPIO_IRQ_EDGE_FALL;
    f.reset_level = level;
    deliver();
}

static void push(unsigned sm, uint32_t v)
{
    if (f.n[sm] < FIFO)
        f.fifo[sm][f.n[sm]++] = v;
    else
        CHECK(0 && "fake PIO FIFO overflow");
}

static void script_step(unsigned spin)
{
    if (pending_read) {
        CHECK(f.n[SM_READ] == 1u);
        if (f.n[SM_READ] != 0u) {
            uint8_t got = (uint8_t)pio_sm_get(pio0, SM_READ);
            CHECK(got == pending_expect);
        }
        if (spin - push_spin > max_read_latency)
            max_read_latency = spin - push_spin;
        /* A DEVSEL read must be served by the next Core 1 idle poll
         * turn even while a job is BUSY: no inline hashing/bulk copy. */
        CHECK(spin - push_spin <= 1u);
        pending_read = 0;
    } else {
        /* Writes, IOSEL/IOSTROBE reads and stale cycles must never
         * queue a D0..D7 reply. */
        CHECK(f.n[SM_READ] == 0u);
    }
    if (script_pc >= script_len)
        longjmp(f.done, 1);
    {
        const ScriptOp *op = &script_ops[script_pc++];
        switch (op->kind) {
        case OP_WRITE:
            push(SM_ADDR, CYCLE(op->addr, 0));
            push(SM_WRITE, op->val);
            break;
        case OP_READ:
            pending_read = 1;
            pending_expect = op->expect;
            push_spin = spin;
            push(SM_ADDR, CYCLE(op->addr, 1));
            break;
        case OP_READ_NONE:
            push(SM_ADDR, CYCLE(op->addr, 1));
            break;
        case OP_WORKER:
            (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, op->budget);
            break;
        case OP_WORKER_ABORT:
            /* Finish the hash on Core 0, then deliver a GPIO reset
             * before returning to Core 1's next poll/publication. */
            (void)wpu_a2pico2_slot1_fast_worker_step(&g_fast, op->budget);
            set_reset(0);
            set_reset(1);
            break;
        case OP_RESET_PULSE:
            set_reset(0);
            set_reset(1);
            break;
        case OP_RESET_LOW:
            set_reset(0);
            break;
        case OP_END:
        default:
            longjmp(f.done, 1);
        }
    }
}

void tight_loop_contents(void)
{
    if (++f.spins > 2000u || f.spin == NULL)
        longjmp(f.done, 1);
    f.spin(f.spins);
}

void stdio_init_all(void) {}
void sleep_ms(uint32_t ms)
{
    (void)ms;
    if (main_sleep_exit)
        longjmp(main_done, 1);
}
bool set_sys_clock_khz(uint32_t k, bool r) { (void)k; (void)r; return true; }
void multicore_launch_core1(void (*e)(void)) { (void)e; }
uint32_t save_and_disable_interrupts(void)
{
    uint32_t s = (uint32_t)f.masked;
    f.masked = 1;
    return s;
}
void restore_interrupts(uint32_t s) { f.masked = (int)s; deliver(); }
void gpio_init(uint g) { f.func[g] = GPIO_FUNC_SIO; }
void gpio_set_function(uint g, int fn) { f.func[g] = fn; }
void gpio_disable_pulls(uint g) { (void)g; }
void gpio_set_input_enabled(uint g, bool on) { (void)g; (void)on; }
void gpio_set_dir(uint g, bool out) { if (g == WPU_A2P2_GPIO_LED) { f.led_out = out; } else { CHECK(!out); } }
void gpio_put(uint g, bool v) { if (g == WPU_A2P2_GPIO_LED) { f.led_level = v; f.led_puts++; } }
void gpio_set_drive_strength(uint g, int strength) { f.drive[g] = strength; }
void gpio_set_input_hysteresis_enabled(uint g, bool on) { f.hyst[g] = on; }
bool gpio_get(uint g)
{
    if (g == WPU_A2P2_GPIO_ENBL)
        return f.enbl != 0;
    return f.reset_level != 0;
}
void gpio_set_irq_enabled_with_callback(uint g, uint32_t ev, bool on,
                                        gpio_irq_callback_t cb)
{
    (void)g; (void)ev;
    f.cb = cb;
    f.cb_on = on;
}
void pio_gpio_init(PIO p, uint g) { (void)p; f.func[g] = GPIO_FUNC_PIO0; }
void pio_claim_sm_mask(PIO p, uint m) { (void)p; (void)m; }
uint pio_add_program(PIO p, const pio_program_t *x) { (void)p; (void)x; return 0; }
void pio_sm_init(PIO p, uint sm, uint off, const pio_sm_config *c)
{
    (void)p; (void)off; (void)c;
    f.n[sm] = 0;
}
void pio_set_sm_mask_enabled(PIO p, uint32_t mask, bool on)
{
    (void)p;
    f.sm_on = on ? (f.sm_on | mask) : (f.sm_on & ~mask);
}
void pio_sm_set_pindirs_with_mask(PIO p, uint sm, uint32_t d, uint32_t mask)
{
    (void)p; (void)sm;
    f.pindirs = (f.pindirs & ~mask) | (d & mask);
}
void pio_interrupt_clear(PIO p, uint irq) { (void)p; f.pio_irq &= ~(1u << irq); }
bool pio_sm_is_rx_fifo_empty(PIO p, uint sm)
{
    (void)p;
    return f.n[sm] == 0;
}
bool pio_sm_is_tx_fifo_full(PIO p, uint sm) { (void)p; return f.n[sm] >= 4; }
uint32_t pio_sm_get(PIO p, uint sm)
{
    uint32_t v;
    (void)p;
    CHECK(f.n[sm] != 0);
    v = f.fifo[sm][0];
    if (f.n[sm] != 0)
        memmove(f.fifo[sm], f.fifo[sm] + 1, --f.n[sm] * sizeof v);
    return v;
}
void pio_sm_put(PIO p, uint sm, uint32_t v) { (void)p; push(sm, v); }

/* --- runner ------------------------------------------------------------ */
static void run_script(const ScriptOp *ops, unsigned len)
{
    memset(&f, 0, sizeof f);
    memset(&g_bus, 0, sizeof g_bus);
    memset(&g_safe, 0, sizeof g_safe);
    g_epoch = 0;
    g_devsel_rd = 0;
    g_devsel_wr = 0;
    g_resets = 0;
    g_enbl_cycles = 0;
    g_dropped_late = 0;
    wpu_a2pico2_slot1_fast_reset(&g_fast);
    script_ops = ops;
    script_len = len;
    script_pc = 0;
    pending_read = 0;
    push_spin = 0;
    max_read_latency = 0;
    f.reset_level = 1;
    f.spin = script_step;
    if (setjmp(f.done) == 0)
        wpu_core1();
    f.masked = 0;
    f.in_irq = 0;
}

static void check_data_pins_on_pio(void)
{
    unsigned g;
    for (g = WPU_A2P2_GPIO_DATA; g < WPU_A2P2_GPIO_DATA + 8u; g++)
        CHECK(f.func[g] == GPIO_FUNC_PIO0);
}

static void test_armed_lock(void)
{
    ScriptOp ops[] = { { OP_END, 0, 0, 0, 0 } };
    unsigned g;
    run_script(ops, 0);
    CHECK(wpu_bus_safe_locked(&g_safe) == 1);
    CHECK(f.sm_on == ALL_SMS);
    CHECK((f.pindirs & WPU_DATA_MASK) == 0u);
    check_data_pins_on_pio();
    /* A2-3643 upstream pad parity: GPIO 2..22 all PIO0, hysteresis
     * off, 12 mA drive after wpu_bus_timing_lock(). */
    for (g = WPU_A2P2_GPIO_ADDR; g <= WPU_A2P2_GPIO_RW; g++) {
        CHECK(f.func[g] == GPIO_FUNC_PIO0);
        CHECK(f.drive[g] == GPIO_DRIVE_STRENGTH_12MA);
        CHECK(f.hyst[g] == 0);
    }
    CHECK(f.func[WPU_A2P2_GPIO_ENBL] == GPIO_FUNC_PIO0);
    CHECK(f.func[WPU_A2P2_GPIO_RW] == GPIO_FUNC_PIO0);
    CHECK(f.func[WPU_A2P2_GPIO_PHI0] == GPIO_FUNC_PIO0);
    /* LED (GPIO 28) is an output tracking sm_enabled (armed here). */
    CHECK(f.led_out == 1);
    CHECK(g_bus.sm_enabled == 1u);
    CHECK(f.led_level == 1);
}

/* A2-3643: busctrl PROC1 priority is programmed in main() before
 * Core 1 launch. sleep_ms longjmps out of the heartbeat loop. */
static void test_busctrl_priority(void)
{
    fake_busctrl.priority = 0;
    main_sleep_exit = 1;
    if (setjmp(main_done) == 0)
        wpu_fw_main();
    main_sleep_exit = 0;
    CHECK((fake_busctrl.priority & BUSCTRL_BUS_PRIORITY_PROC1_BITS) != 0u);
}

/* A2-3643: LED off while RESET holds the bus released. */
static void test_led_off_in_reset(void)
{
    ScriptOp ops[] = { { OP_RESET_LOW, 0, 0, 0, 0 },
                       { OP_END, 0, 0, 0, 0 } };
    run_script(ops, 2);
    CHECK(g_bus.sm_enabled == 0u);
    CHECK(f.led_level == 0);
}

/* Build CLEAR + payload + OP/LEN + START for SHA256("abc"). */
static unsigned stage_abc(ScriptOp *ops, unsigned n)
{
    static const uint8_t abc[3] = {'a', 'b', 'c'};
    unsigned i;
    ops[n++] = (ScriptOp){ OP_WRITE, 0x095u, 0x02u, 0, 0 }; /* CLEAR */
    for (i = 0; i < 3; i++)
        ops[n++] = (ScriptOp){ OP_WRITE, 0x096u, abc[i], 0, 0 };
    ops[n++] = (ScriptOp){ OP_WRITE, 0x097u, 2u, 0, 0 }; /* SHA256 */
    ops[n++] = (ScriptOp){ OP_WRITE, 0x098u, 3u, 0, 0 }; /* LENLO */
    ops[n++] = (ScriptOp){ OP_WRITE, 0x099u, 0u, 0, 0 }; /* LENHI */
    ops[n++] = (ScriptOp){ OP_WRITE, 0x095u, 0x80u, 0, 0 }; /* START */
    return n;
}

static void test_full_transaction_while_busy(void)
{
    static const uint8_t sha_abc[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,
        0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,
        0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
    };
    ScriptOp ops[128];
    unsigned n = 0, i;

    n = stage_abc(ops, n);
    /* $C094 STATUS and $C091 ID1 are served while BUSY; a FIFO write
     * while BUSY is ignored and must not alter the digest. */
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, WPU_S1F_STATUS_BUSY, 0 };
    ops[n++] = (ScriptOp){ OP_WRITE, 0x096u, 0xFFu, 0, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x091u, 0, 'P', 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, WPU_S1F_STATUS_BUSY, 0 };
    /* Core 0 computes in one scripted slice; next Core 1 poll publishes
     * the generation-matched DONE. */
    ops[n++] = (ScriptOp){ OP_WORKER, 0, 0, 0, 64u };
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, WPU_S1F_STATUS_DONE, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x09Eu, 0, 32u, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x09Fu, 0, 0u, 0 };
    for (i = 0; i < 32u; i++)
        ops[n++] = (ScriptOp){ OP_READ, 0x096u, 0, sha_abc[i], 0 };
    /* No drive on IOSEL/IOSTROBE reads; done status stays readable. */
    ops[n++] = (ScriptOp){ OP_READ_NONE, 0x100u, 0, 0, 0 };
    ops[n++] = (ScriptOp){ OP_READ_NONE, 0x800u, 0, 0, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, WPU_S1F_STATUS_DONE, 0 };
    ops[n++] = (ScriptOp){ OP_END, 0, 0, 0, 0 };

    CHECK(n <= sizeof ops / sizeof ops[0]);
    run_script(ops, n);
    CHECK(failures == 0);
    CHECK(max_read_latency <= 1u);
    CHECK(g_fast.out_len == 32u);
    CHECK(g_fast.status == WPU_S1F_STATUS_DONE);
    CHECK(g_devsel_rd > 0u && g_devsel_wr > 0u);
    /* A2-3643 diagnostics: cycles counted, none dropped on time,
     * and the LED blinked on DEVSEL activity (ends at sm level). */
    CHECK(g_enbl_cycles > 0u);
    CHECK(g_dropped_late == 0u);
    CHECK(f.led_puts > 4u);
    CHECK(f.led_level == 1);
}

static void test_reset_during_busy(void)
{
    ScriptOp ops[32];
    unsigned n = 0;

    n = stage_abc(ops, n);
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, WPU_S1F_STATUS_BUSY, 0 };
    ops[n++] = (ScriptOp){ OP_RESET_PULSE, 0, 0, 0, 0 };
    /* Poll in the wrapper applies the abort in the publishing context. */
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x09Eu, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x096u, 0, 0u, 0 };
    /* Even if Core 0 finishes/wraps up the stale generation, no DONE. */
    ops[n++] = (ScriptOp){ OP_WORKER, 0, 0, 0, 64u };
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_END, 0, 0, 0, 0 };

    run_script(ops, n);
    CHECK(failures == 0);
    CHECK(!wpu_a2pico2_slot1_fast_busy(&g_fast));
    CHECK(g_fast.status == 0u && g_fast.out_len == 0u && g_fast.result == 0u);
}

/* IRQ-01: abort delivered after Core 0 has produced the result but
 * before Core 1's next poll can publish DONE. */
static void test_abort_between_last_byte_and_publication(void)
{
    ScriptOp ops[32];
    unsigned n = 0;

    n = stage_abc(ops, n);
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, WPU_S1F_STATUS_BUSY, 0 };
    ops[n++] = (ScriptOp){ OP_WORKER_ABORT, 0, 0, 0, 64u };
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x09Eu, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x096u, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_END, 0, 0, 0, 0 };

    run_script(ops, n);
    CHECK(failures == 0);
    CHECK(!wpu_a2pico2_slot1_fast_busy(&g_fast));
    CHECK(g_fast.status == 0u && g_fast.out_len == 0u && g_fast.result == 0u);
}

static void test_ctrl_reset_during_busy(void)
{
    ScriptOp ops[32];
    unsigned n = 0;

    n = stage_abc(ops, n);
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, WPU_S1F_STATUS_BUSY, 0 };
    ops[n++] = (ScriptOp){ OP_WRITE, 0x095u, 0x01u, 0, 0 }; /* CTRL RESET */
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x09Eu, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_READ, 0x096u, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_WORKER, 0, 0, 0, 64u };
    ops[n++] = (ScriptOp){ OP_READ, 0x094u, 0, 0u, 0 };
    ops[n++] = (ScriptOp){ OP_END, 0, 0, 0, 0 };

    run_script(ops, n);
    CHECK(failures == 0);
    /* CTRL RESET cleared metadata but left staged input bytes intact. */
    CHECK(g_fast.in_buf[0][0] == 'a');
    CHECK(g_fast.in_buf[0][1] == 'b');
    CHECK(g_fast.in_buf[0][2] == 'c');
    CHECK(g_fast.in_staged == 0u && g_fast.in_len == 0u);
    CHECK(!wpu_a2pico2_slot1_fast_busy(&g_fast));
    CHECK(g_fast.status == 0u && g_fast.out_len == 0u);
}

int main(void)
{
    test_armed_lock();
    test_busctrl_priority();
    test_led_off_in_reset();
    test_full_transaction_while_busy();
    test_reset_during_busy();
    test_abort_between_last_byte_and_publication();
    test_ctrl_reset_during_busy();
    printf("test_wpu_a2pico2_slot1_fw_armed: %d checks, %d failures\n",
           checks, failures);
    return failures == 0 ? 0 : 1;
}
