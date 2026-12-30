/* Host stand-in for vendor/a2pico/a2pico.h: same upstream API surface,
 * but the inline FIFO accesses route through the fake-Pico hooks so the
 * Slot-1 wrapper can be scripted from tests (A2-3659). The real vendored
 * a2pico2.c is still linked and defines a2pico_init/a2pico_led/etc. */
#ifndef _A2PICO_H
#define _A2PICO_H

#include "fake_pico.h"

void a2pico_init(void (*core1handler)(void));
void a2pico_resethandler(void (*handler)(bool asserted));
int a2pico_led(void);

static __always_inline uint32_t a2pico_getaddr(void)
{
    return fake_a2pico_getaddr();
}

static __always_inline uint32_t a2pico_getdata(void)
{
    return fake_a2pico_getdata();
}

static __always_inline void a2pico_putdata(uint32_t data)
{
    fake_a2pico_putdata(data);
}

#endif
