/* fake_pico.h - just enough of the Pico SDK to run the Slot-1 Core 1
 * wrapper on the host (A2-3607). Behaviour lives in
 * test_wpu_a2pico2_slot1_fw.c. No electrical or PIO-timing claims. */
#ifndef FAKE_PICO_H
#define FAKE_PICO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef unsigned int uint;
typedef struct { int unused; } pio_sm_config;
typedef struct { int unused; } pio_program_t;
typedef void (*gpio_irq_callback_t)(uint gpio, uint32_t events);
typedef void *PIO;
struct fake_sysinfo { uint32_t package_sel; };

extern struct fake_sysinfo fake_sysinfo;
#define sysinfo_hw (&fake_sysinfo)
#define pio0 ((PIO)0)
#define PICO_RP2350A 0
#define __time_critical_func(f) f
#define GPIO_FUNC_SIO 5
#define GPIO_FUNC_PIO0 6
#define GPIO_IRQ_EDGE_FALL 0x4u
#define GPIO_IRQ_EDGE_RISE 0x8u
/* SDK enum gpio_drive_strength values (A2-3643 pad-parity tests). */
#define GPIO_DRIVE_STRENGTH_2MA  0
#define GPIO_DRIVE_STRENGTH_4MA  1
#define GPIO_DRIVE_STRENGTH_8MA  2
#define GPIO_DRIVE_STRENGTH_12MA 3

void tight_loop_contents(void);
void stdio_init_all(void);
void sleep_ms(uint32_t ms);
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
#endif
