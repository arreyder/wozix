/* test_wpu_a2pico2_slot1_fw.c - run the real Slot-1 Core 1 wrapper against
 * a fake Pico SDK (A2-3607): pinmux after arming, and RESET edges landing at
 * chosen points of the service loop. HOST only; PIO timing is not modelled. */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "fake_pico.h"
#include "wpu_a2pico2_slot1.h"

/* The wrapper gets this descriptor in place of the shipped UNPROBED one. */
static wpu_pinmap_t t_pins;
static wpu_board_t t_board;
static int t_probed;

static const wpu_board_t *test_board(void)
{
    t_board = *wpu_board_a2pico2_slot1();
    t_pins = *t_board.pins;
    if (t_probed)
        t_pins.flags = WPU_PINMAP_FLAG_CONTINUITY_VERIFIED;
    t_board.pins = &t_pins;
    return &t_board;
}

#define wpu_board_a2pico2_slot1 test_board
#define wpu_mmio_reset fake_mmio_reset
#define wpu_mmio_read fake_mmio_read
#define wpu_mmio_write fake_mmio_write
#define main wpu_fw_main
#include "../pico/main_a2pico2_slot1.c"
#undef main

#define SM_ADDR  0
#define SM_READ  1
#define SM_WRITE 2
#define FIFO 8

struct fake_sysinfo fake_sysinfo;

static struct {
    int func[32];
    uint32_t pindirs, sm_on, pio_irq, pending;
    uint32_t fifo[3][FIFO];
    unsigned n[3];
    int reset_level, masked, in_irq, cb_on;
    gpio_irq_callback_t cb;
    unsigned spins, writes, stray_releases;
    uint8_t last_reg, last_val;
    void (*spin)(unsigned n);
    void (*on_read)(void);
    jmp_buf done;
} f;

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
}

void tight_loop_contents(void)
{
    if (++f.spins > 200u || f.spin == NULL)
        longjmp(f.done, 1);
    f.spin(f.spins);
}

void stdio_init_all(void) {}
void sleep_ms(uint32_t ms) { (void)ms; }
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
void gpio_set_dir(uint g, bool out) { (void)g; CHECK(!out); }
bool gpio_get(uint g) { (void)g; return f.reset_level != 0; }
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
    if (!on && !f.in_irq && !f.masked && f.sm_on) {
        /* A thread-context release: let a RESET rise land inside it. */
        f.stray_releases++;
        set_reset(1);
    }
    f.sm_on = on ? (f.sm_on | mask) : (f.sm_on & ~mask);
}
void pio_sm_set_pindirs_with_mask(PIO p, uint sm, uint32_t d, uint32_t mask)
{
    (void)p; (void)sm;
    f.pindirs = (f.pindirs & ~mask) | (d & mask);
}
void pio_interrupt_clear(PIO p, uint irq) { (void)p; f.pio_irq &= ~(1u << irq); }
bool pio_sm_is_rx_fifo_empty(PIO p, uint sm) { (void)p; return f.n[sm] == 0; }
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

void fake_mmio_reset(wpu_mmio_t *m) { (void)m; }
uint8_t fake_mmio_read(const wpu_mmio_t *m, unsigned reg)
{
    (void)m; (void)reg;
    if (f.on_read != NULL)
        f.on_read();
    return 0x5Au;
}
void fake_mmio_write(wpu_mmio_t *m, unsigned reg, uint8_t val)
{
    (void)m;
    f.writes++;
    f.last_reg = (uint8_t)reg;
    f.last_val = val;
}

/* --- scenarios ---------------------------------------------------------- */
#define CYCLE(addr, rw) ((uint32_t)(addr) | ((rw) ? WPU_A2P2_RW_BIT : 0u))
#define ALL_SMS 0x7u

static void run(int probed, int reset_level, void (*spin)(unsigned))
{
    memset(&f, 0, sizeof f);
    memset(&g_bus, 0, sizeof g_bus);
    memset(&g_safe, 0, sizeof g_safe);
    t_probed = probed;
    f.reset_level = reset_level;
    f.spin = spin;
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

static void s_held(unsigned n)
{
    if (n == 2)
        set_reset(0);
    if (n == 50)
        set_reset(1);
}

static void s_boot_in_reset(unsigned n)
{
    if (n == 5) {
        CHECK(f.sm_on == 0u);
        set_reset(1);
    }
}

static void s_pulse(unsigned n)
{
    if (n == 3) {
        f.masked = 1;
        set_reset(0);
        set_reset(1);
        f.masked = 0;
        deliver(); /* one call, FALL|RISE */
    }
}

static void s_write_cut(unsigned n)
{
    if (n == 2)
        push(SM_ADDR, CYCLE(0x091u, 0)); /* data byte never arrives */
    if (n == 5) {
        f.pio_irq |= 1u << 1;
        set_reset(0);
        set_reset(1);
        CHECK((f.pio_irq & (1u << 1)) == 0u);
    }
    if (n == 8) {
        push(SM_ADDR, CYCLE(0x092u, 0));
        push(SM_WRITE, 0x77u);
    }
}

static void s_one_read(unsigned n)
{
    if (n == 2)
        push(SM_ADDR, CYCLE(0x090u, 1));
}

static void r_reset_during_read(void)
{
    set_reset(0);
    set_reset(1);
}

int main(void)
{
    /* Gate closed (the shipped state): nothing armed, D0..D7 inputs. */
    run(0, 1, NULL);
    CHECK(f.sm_on == 0u && f.pindirs == 0u);
    CHECK(wpu_bus_safe_locked(&g_safe) == 0);

    /* Gate open: arms, and D0..D7 belong to PIO0 as inputs (FW-01). */
    run(1, 1, NULL);
    CHECK(wpu_bus_safe_locked(&g_safe) == 1);
    CHECK(f.sm_on == ALL_SMS);
    CHECK((f.pindirs & WPU_DATA_MASK) == 0u);
    check_data_pins_on_pio();

    /* RESET held then released: the loop never releases by itself (FW-02). */
    run(1, 1, s_held);
    CHECK(f.stray_releases == 0u);
    CHECK(f.sm_on == ALL_SMS && g_bus.sm_enabled == 1u);
    check_data_pins_on_pio();

    run(1, 0, s_boot_in_reset);
    CHECK(f.sm_on == ALL_SMS);

    run(1, 1, s_pulse);
    CHECK(f.sm_on == ALL_SMS);

    /* A write cut off by RESET is dropped, not paired with later data. */
    run(1, 1, s_write_cut);
    CHECK(f.writes == 1u && f.last_reg == 2u && f.last_val == 0x77u);

    run(1, 1, s_one_read);
    CHECK(f.n[SM_READ] == 1u);

    /* RESET between latch and reply: no stale byte may reach the read SM. */
    memset(&f, 0, sizeof f);
    f.on_read = NULL;
    t_probed = 1;
    memset(&g_bus, 0, sizeof g_bus);
    memset(&g_safe, 0, sizeof g_safe);
    f.reset_level = 1;
    f.spin = s_one_read;
    f.on_read = r_reset_during_read;
    if (setjmp(f.done) == 0)
        wpu_core1();
    CHECK(f.n[SM_READ] == 0u);
    CHECK(f.sm_on == ALL_SMS);

    printf("test_wpu_a2pico2_slot1_fw: %d checks, %d failures\n",
           checks, failures);
    return failures == 0 ? 0 : 1;
}
