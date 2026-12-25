/* Host stand-in: only needed if a host test compiles WPU_SELFTEST_BENCH. */
#include "fake_pico.h"
struct fake_m33 {
    volatile uint32_t dwt_ctrl;
    volatile uint32_t dwt_cyccnt;
    volatile uint32_t demcr;
};
extern struct fake_m33 fake_m33_hw;
#define m33_hw (&fake_m33_hw)
#define M33_DEMCR_TRCENA_BITS 0x01000000u
#define M33_DWT_CTRL_CYCCNTENA_BITS 0x00000001u
