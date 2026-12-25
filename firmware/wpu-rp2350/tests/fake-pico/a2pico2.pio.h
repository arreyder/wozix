/* Host stand-in for the pioasm output of vendor/a2pico/a2pico2.pio.
 * Matches the upstream .define public / .program symbols so the real
 * vendored a2pico2.c compiles and links unchanged (A2-3659). */
#ifndef _A2PICO2_PIO_H
#define _A2PICO2_PIO_H

#include "fake_pico.h"

#define GPIO_PHI0 1
#define GPIO_ADDR 2
#define GPIO_DATA 14
#define GPIO_RW 22
#define SIZE_ADDR 21
#define SIZE_DATA 8
#define GPIO_ENBL 26
#define GPIO_RESET 27
#define GPIO_DEVSEL 26
#define GPIO_IOSEL 27
#define GPIO_IOSTRB 28
#define SIZE_ENBL 3

#define FAKE_PROG(n) \
    static const pio_program_t n##_program; \
    static inline pio_sm_config n##_program_get_default_config(uint o) \
    { pio_sm_config c = {0}; (void)o; return c; } \
    static inline void n##_program_set_config(pio_sm_config *c) { (void)c; }
FAKE_PROG(addr)
FAKE_PROG(addr_indirect)
FAKE_PROG(write)
FAKE_PROG(read)
FAKE_PROG(read_indirect)
FAKE_PROG(sync)
FAKE_PROG(devsel)
FAKE_PROG(iosel)
FAKE_PROG(iostrb)

#endif
