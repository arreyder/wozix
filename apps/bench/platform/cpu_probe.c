/* Hardware/soft stack pointer probes for cc65 and LLVM-MOS. */
#include <stdint.h>
#include "platform.h"

#if defined(__CC65__)

uint8_t hw_sp(void)
{
    static uint8_t s;
    __asm__("tsx");
    __asm__("stx %v", s);
    return s;
}

/* c_sp is the cc65 runtime's zero-page C stack pointer (asm name, not a C
 * symbol: a C extern would be mangled to _c_sp). */
uint8_t *sw_sp(void)
{
    static uint16_t v;
    __asm__("lda c_sp");
    __asm__("sta %v", v);
    __asm__("lda c_sp+1");
    __asm__("sta %v+1", v);
    return (uint8_t *)v;
}

#elif defined(__mos__)

__attribute__((noinline)) uint8_t hw_sp(void)
{
    uint8_t s;
    __asm__ volatile("tsx" : "=x"(s));
    return s;
}

uint8_t *sw_sp(void)
{
    uint8_t lo, hi;
    /* __rc0/__rc1 is the LLVM-MOS soft stack pointer (imaginary reg rs0). */
    __asm__ volatile("lda __rc0\n\tldx __rc1" : "=a"(lo), "=x"(hi));
    return (uint8_t *)(uint16_t)(lo | ((uint16_t)hi << 8));
}

#else
#error "cpu_probe.c is for 6502 targets only"
#endif
