/* fake_pico_sdk.c - minimal fake Pico SDK runtime shared by the two
 * Slot-1 firmware host tests (A2-3659). Records every GPIO/PIO/IRQ side
 * effect in fake_state so the tests can prove the UNPROBED gate is silent
 * and the armed path uses the vendored upstream PIO/GPIO setup. */
#include <string.h>

#include "fake_pico.h"
#include "hardware/structs/busctrl.h"

pio_hw_t fake_pio0;
pio_hw_t fake_pio1;
struct fake_sysinfo fake_sysinfo;
struct fake_sio fake_sio_hw;
fake_busctrl_t fake_busctrl;
fake_pico_state_t fake_state;

void fake_state_reset(void)
{
    unsigned i;

    memset(&fake_state, 0, sizeof(fake_state));
    memset(&fake_pio0, 0, sizeof(fake_pio0));
    memset(&fake_pio1, 0, sizeof(fake_pio1));
    memset(&fake_sysinfo, 0, sizeof(fake_sysinfo));
    memset(&fake_sio_hw, 0, sizeof(fake_sio_hw));
    memset(&fake_busctrl, 0, sizeof(fake_busctrl));
    for (i = 0; i < 48u; i++) {
        fake_state.func[i] = -1;
        fake_state.dir[i] = -1;
        fake_state.out_level[i] = -1;
        fake_state.drive[i] = -1;
        fake_state.hyst[i] = -1;
    }
    fake_state.spin_limit = 1000000u;
    fake_state.enbl_level = 1;
    fake_state.reset_level = 0;
}

static void fake_check_spin_limit(void)
{
    fake_state.spins++;
    if (fake_state.spin_hook != NULL &&
        fake_state.spin_hook(fake_state.spins) != 0)
        return;
    if (fake_state.spin_limit != 0u &&
        fake_state.spins > fake_state.spin_limit) {
        longjmp(fake_state.done, 1);
    }
}

void tight_loop_contents(void)
{
    fake_check_spin_limit();
}

void stdio_init_all(void)
{
}

void sleep_ms(uint32_t ms)
{
    fake_state.time_us += ms * 1000u;
    if (fake_state.sleep_hook != NULL)
        fake_state.sleep_hook(ms);
}

uint32_t time_us_32(void)
{
    return fake_state.time_us;
}

bool set_sys_clock_khz(uint32_t khz, bool required)
{
    (void)required;
    fake_state.clock_khz = khz;
    fake_state.clock_set_calls++;
    return true;
}

void multicore_launch_core1(void (*entry)(void))
{
    fake_state.core1_entry = entry;
    fake_state.core1_launch_calls++;
}

void fake_deliver_irq(void)
{
    if (fake_state.cb == NULL || !fake_state.cb_on)
        return;
    while (fake_state.pending_edges != 0u && !fake_state.masked &&
           !fake_state.in_irq) {
        uint32_t ev = fake_state.pending_edges;
        fake_state.pending_edges = 0u;
        fake_state.in_irq = 1;
        fake_state.cb(fake_state.irq_gpio, ev);
        fake_state.in_irq = 0;
    }
}

uint32_t save_and_disable_interrupts(void)
{
    uint32_t state = fake_state.masked ? 1u : 0u;
    fake_state.masked = 1;
    return state;
}

void restore_interrupts(uint32_t state)
{
    fake_state.masked = (state != 0u) ? 1 : 0;
    fake_deliver_irq();
}

void gpio_init(uint gpio)
{
    if (gpio < 48u) {
        fake_state.func[gpio] = GPIO_FUNC_SIO;
        fake_state.dir[gpio] = 0;
    }
    fake_state.gpio_init_calls++;
}

void gpio_set_function(uint gpio, int func)
{
    if (gpio < 48u)
        fake_state.func[gpio] = func;
    fake_state.gpio_set_function_calls++;
}

void gpio_disable_pulls(uint gpio)
{
    if (gpio < 48u)
        fake_state.pulls_disabled[gpio] = 1;
    fake_state.gpio_disable_pulls_calls++;
}

void gpio_set_input_enabled(uint gpio, bool on)
{
    if (gpio < 48u)
        fake_state.input_enabled[gpio] = on ? 1 : 0;
    fake_state.gpio_set_input_enabled_calls++;
}

void gpio_set_dir(uint gpio, bool out)
{
    if (gpio < 48u)
        fake_state.dir[gpio] = out ? 1 : 0;
    fake_state.gpio_set_dir_calls++;
}

void gpio_put(uint gpio, bool value)
{
    if (gpio < 48u)
        fake_state.out_level[gpio] = value ? 1 : 0;
    fake_state.gpio_put_calls++;
    if (fake_state.put_hook != NULL)
        fake_state.put_hook(gpio, value, value ? 1 : 0);
}

void gpio_set_drive_strength(uint gpio, int strength)
{
    if (gpio < 48u)
        fake_state.drive[gpio] = strength;
    fake_state.gpio_set_drive_calls++;
}

void gpio_set_input_hysteresis_enabled(uint gpio, bool on)
{
    if (gpio < 48u)
        fake_state.hyst[gpio] = on ? 1 : 0;
    fake_state.gpio_set_hyst_calls++;
}

void gpio_set_inover(uint gpio, int value)
{
    if (gpio < 48u)
        fake_state.inover[gpio] = value;
    fake_state.gpio_set_inover_calls++;
}

bool gpio_get(uint gpio)
{
    if (gpio == 26u)
        return fake_state.enbl_level != 0;
    if (gpio == 27u)
        return fake_state.reset_level != 0;
    if (gpio == 41u)
        return false;
    if (gpio < 48u)
        return fake_state.out_level[gpio] > 0;
    return false;
}

void gpio_set_irq_enabled_with_callback(uint gpio, uint32_t events, bool on,
                                        gpio_irq_callback_t cb)
{
    fake_state.irq_gpio = gpio;
    (void)events;
    fake_state.cb_on = on ? 1 : 0;
    fake_state.cb = cb;
}

void fake_set_reset_level(int level)
{
    if ((level != 0) != (fake_state.reset_level != 0))
        fake_state.pending_edges |=
            level ? GPIO_IRQ_EDGE_RISE : GPIO_IRQ_EDGE_FALL;
    fake_state.reset_level = level ? 1 : 0;
    fake_deliver_irq();
}

void fake_set_enbl_level(int level)
{
    fake_state.enbl_level = level ? 1 : 0;
}

void pio_gpio_init(PIO pio, uint gpio)
{
    (void)pio;
    if (gpio < 48u)
        fake_state.func[gpio] = GPIO_FUNC_PIO0;
    fake_state.pio_gpio_init_calls++;
}

void pio_claim_sm_mask(PIO pio, uint mask)
{
    if (pio == pio0)
        fake_state.sm_claim_pio0 |= mask;
    else if (pio == pio1)
        fake_state.sm_claim_pio1 |= mask;
}

uint pio_add_program(PIO pio, const pio_program_t *p)
{
    (void)pio;
    (void)p;
    fake_state.pio_prog_added++;
    return (uint)((fake_state.pio_prog_added - 1u) * 8u);
}

void pio_sm_init(PIO pio, uint sm, uint offset, const pio_sm_config *c)
{
    (void)pio;
    (void)sm;
    (void)offset;
    (void)c;
    fake_state.pio_sm_init_calls++;
}

void pio_set_sm_mask_enabled(PIO pio, uint32_t mask, bool on)
{
    if (on) {
        if (pio == pio0)
            fake_state.sm_enabled_pio0 |= mask;
        else if (pio == pio1)
            fake_state.sm_enabled_pio1 |= mask;
    } else {
        if (pio == pio0)
            fake_state.sm_enabled_pio0 &= ~mask;
        else if (pio == pio1)
            fake_state.sm_enabled_pio1 &= ~mask;
        fake_state.sm_disable_calls++;
    }
}

void pio_sm_set_pindirs_with_mask(PIO pio, uint sm, uint32_t dirs,
                                  uint32_t mask)
{
    (void)pio;
    (void)sm;
    fake_state.pindirs = (fake_state.pindirs & ~mask) | (dirs & mask);
    fake_state.pio_pindirs_calls++;
}

void pio_interrupt_clear(PIO pio, uint irq)
{
    (void)pio;
    if (irq < 32u) {
        fake_state.pio_irq_pending &= ~(1u << irq);
        fake_state.pio_irq_cleared |= 1u << irq;
    }
    fake_state.pio_irq_clear_calls++;
}

bool pio_sm_is_rx_fifo_empty(PIO pio, uint sm)
{
    return (pio->fstat & (1u << (PIO_FSTAT_RXEMPTY_LSB + sm))) != 0u;
}

bool pio_sm_is_tx_fifo_full(PIO pio, uint sm)
{
    (void)pio;
    (void)sm;
    return false;
}

uint32_t pio_sm_get(PIO pio, uint sm)
{
    return pio->rxf[sm];
}

void pio_sm_put(PIO pio, uint sm, uint32_t data)
{
    pio->txf[sm] = data;
}

void adc_init(void)
{
    fake_state.adc_init_calls++;
}

void adc_gpio_init(uint gpio)
{
    (void)gpio;
}

void adc_select_input(uint input)
{
    (void)input;
    fake_state.adc_select_calls++;
}

uint16_t adc_read(void)
{
    return 0xFFFFu;
}

void flash_do_cmd(const uint8_t *txbuf, uint8_t *rxbuf, size_t count)
{
    (void)txbuf;
    if (rxbuf != NULL)
        memset(rxbuf, 0, count);
    fake_state.flash_cmd_calls++;
}

uint32_t fake_a2pico_getaddr(void)
{
    fake_state.getaddr_calls++;
    if (fake_state.getaddr_hook != NULL)
        return fake_state.getaddr_hook();
    return 0u;
}

uint32_t fake_a2pico_getdata(void)
{
    fake_state.getdata_calls++;
    if (fake_state.getdata_hook != NULL)
        return fake_state.getdata_hook();
    return 0u;
}

void fake_a2pico_putdata(uint32_t data)
{
    fake_state.putdata_calls++;
    if (fake_state.putdata_calls <=
        sizeof(fake_state.putdata_log) / sizeof(fake_state.putdata_log[0]))
        fake_state.putdata_log[fake_state.putdata_calls - 1u] = data;
    fake_pio0.txf[1] = data;
    if (fake_state.putdata_hook != NULL)
        fake_state.putdata_hook(data);
}
