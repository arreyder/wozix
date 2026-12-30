/* fake_pico.h - host fake of the small Pico SDK surface used by the
 * A2Pico2 Slot-1 firmware wrapper and the vendored upstream a2pico2.c
 * (A2-3607/A2-3659). Behaviour lives in fake_pico_sdk.c plus per-test
 * script hooks. No electrical or PIO-timing claims. */
#ifndef FAKE_PICO_H
#define FAKE_PICO_H

/* Main firmware uses the scripted getaddr hook instead of the vendor
 * inline wait+dequeue on the host. */
#define WPU_A2PICO2_FAKE_PICO 1

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef unsigned int uint;
typedef struct { int unused; } pio_sm_config;
typedef struct { int unused; } pio_program_t;
typedef void (*gpio_irq_callback_t)(uint gpio, uint32_t events);

typedef struct {
    volatile uint32_t fstat;
    volatile uint32_t rxf[4];
    volatile uint32_t txf[4];
    volatile uint32_t dbg_padout;
    volatile uint32_t dbg_padoe;
} pio_hw_t;
typedef pio_hw_t *PIO;

extern pio_hw_t fake_pio0;
extern pio_hw_t fake_pio1;
#define pio0 (&fake_pio0)
#define pio1 (&fake_pio1)

struct fake_sysinfo { uint32_t package_sel; };
extern struct fake_sysinfo fake_sysinfo;

struct fake_sio { volatile uint32_t gpio_in; };
extern struct fake_sio fake_sio_hw;
#define sio_hw (&fake_sio_hw)

#define sysinfo_hw (&fake_sysinfo)
#define PICO_RP2350 1
#define PICO_RP2350A 0
#define PIO_FSTAT_RXEMPTY_LSB 8u
#define __time_critical_func(f) f
#define __no_inline_not_in_flash_func(f) f
#ifndef __always_inline
#define __always_inline inline __attribute__((always_inline))
#endif

#define GPIO_OUT 1
#define GPIO_IN 0
#define GPIO_FUNC_SIO 5
#define GPIO_FUNC_PIO0 6
#define GPIO_FUNC_NULL 0x1f
#define GPIO_IRQ_EDGE_FALL 0x4u
#define GPIO_IRQ_EDGE_RISE 0x8u
/* SDK enum gpio_drive_strength values (A2-3643 pad-parity tests). */
#define GPIO_DRIVE_STRENGTH_2MA  0
#define GPIO_DRIVE_STRENGTH_4MA  1
#define GPIO_DRIVE_STRENGTH_8MA  2
#define GPIO_DRIVE_STRENGTH_12MA 3
/* SDK enum gpio_override values (A2-3659 bench selftest). */
#define GPIO_OVERRIDE_NORMAL 0
#define GPIO_OVERRIDE_INVERT 1
#define GPIO_OVERRIDE_LOW    2
#define GPIO_OVERRIDE_HIGH   3

typedef struct fake_pico_state {
    /* simulation / hooks */
    uint32_t time_us;
    unsigned spins;
    unsigned spin_limit;
    int (*spin_hook)(unsigned spins);
    void (*sleep_hook)(uint32_t ms);
    void (*put_hook)(uint gpio, bool value, int level);
    jmp_buf done;
    int done_armed;

    /* clocks / multicore */
    uint32_t clock_khz;
    unsigned clock_set_calls;
    void (*core1_entry)(void);
    unsigned core1_launch_calls;

    /* gpio */
    int func[48];
    int dir[48];
    int out_level[48];
    int drive[48];
    int hyst[48];
    int pulls_disabled[48];
    int input_enabled[48];
    int inover[48];
    int reset_level;
    int enbl_level;
    unsigned gpio_init_calls;
    unsigned gpio_set_function_calls;
    unsigned gpio_disable_pulls_calls;
    unsigned gpio_set_input_enabled_calls;
    unsigned gpio_set_dir_calls;
    unsigned gpio_put_calls;
    unsigned gpio_set_drive_calls;
    unsigned gpio_set_hyst_calls;
    unsigned gpio_set_inover_calls;

    /* gpio IRQ / reset edge delivery */
    int masked;
    int in_irq;
    int cb_on;
    uint irq_gpio;
    uint32_t pending_edges;
    gpio_irq_callback_t cb;

    /* PIO */
    uint32_t sm_claim_pio0;
    uint32_t sm_claim_pio1;
    uint32_t sm_enabled_pio0;
    uint32_t sm_enabled_pio1;
    unsigned sm_disable_calls;
    unsigned pio_prog_added;
    unsigned pio_sm_init_calls;
    unsigned pio_gpio_init_calls;
    unsigned pio_pindirs_calls;
    uint32_t pindirs;
    uint32_t pio_irq_pending;
    uint32_t pio_irq_cleared;
    unsigned pio_irq_clear_calls;

    /* vendor analog blocks */
    unsigned adc_init_calls;
    unsigned adc_select_calls;
    unsigned flash_cmd_calls;

    /* upstream a2pico.h inline seam */
    uint32_t (*getaddr_hook)(void);
    uint32_t (*getdata_hook)(void);
    void (*putdata_hook)(uint32_t data);
    unsigned getaddr_calls;
    unsigned getdata_calls;
    unsigned putdata_calls;
    uint32_t putdata_log[512];
} fake_pico_state_t;

extern fake_pico_state_t fake_state;

void fake_state_reset(void);
void fake_set_reset_level(int level);
void fake_set_enbl_level(int level);
void fake_deliver_irq(void);

uint32_t fake_a2pico_getaddr(void);
uint32_t fake_a2pico_getdata(void);
void fake_a2pico_putdata(uint32_t data);

/* Pico SDK subset (implemented in fake_pico_sdk.c) */
void tight_loop_contents(void);
void stdio_init_all(void);
void sleep_ms(uint32_t ms);
uint32_t time_us_32(void);
bool set_sys_clock_khz(uint32_t khz, bool required);
void multicore_launch_core1(void (*entry)(void));
uint32_t save_and_disable_interrupts(void);
void restore_interrupts(uint32_t state);

void gpio_init(uint gpio);
void gpio_set_function(uint gpio, int func);
void gpio_disable_pulls(uint gpio);
void gpio_set_input_enabled(uint gpio, bool on);
void gpio_set_dir(uint gpio, bool out);
void gpio_put(uint gpio, bool value);
void gpio_set_drive_strength(uint gpio, int strength);
void gpio_set_input_hysteresis_enabled(uint gpio, bool on);
void gpio_set_inover(uint gpio, int value);
bool gpio_get(uint gpio);
void gpio_set_irq_enabled_with_callback(uint gpio, uint32_t events, bool on,
                                        gpio_irq_callback_t cb);

void pio_gpio_init(PIO pio, uint gpio);
void pio_claim_sm_mask(PIO pio, uint mask);
uint pio_add_program(PIO pio, const pio_program_t *p);
void pio_sm_init(PIO pio, uint sm, uint offset, const pio_sm_config *c);
void pio_set_sm_mask_enabled(PIO pio, uint32_t mask, bool on);
void pio_sm_set_pindirs_with_mask(PIO pio, uint sm, uint32_t dirs,
                                  uint32_t mask);
void pio_interrupt_clear(PIO pio, uint irq);
bool pio_sm_is_rx_fifo_empty(PIO pio, uint sm);
bool pio_sm_is_tx_fifo_full(PIO pio, uint sm);
uint32_t pio_sm_get(PIO pio, uint sm);
void pio_sm_put(PIO pio, uint sm, uint32_t data);

void adc_init(void);
void adc_gpio_init(uint gpio);
void adc_select_input(uint input);
uint16_t adc_read(void);
void flash_do_cmd(const uint8_t *txbuf, uint8_t *rxbuf, size_t count);

#endif
