/* Thin platform layer: character output, cycle timing, stack probes and the
 * Apple II result mailbox. One platform_*.c is linked per build target. */
#ifndef A2LAB_PLATFORM_H
#define A2LAB_PLATFORM_H

#include <stdint.h>

#define CYC_NA  0xFFFFFFFFul   /* no cycle source on this platform */
#define CYC_OVF 0xFFFFFFFEul   /* measurement overflowed the timer  */

void plat_init(void);
void plat_putc(char c);
void plat_nl(void);
void plat_exit(uint8_t fails);

/* Elapsed CPU cycles between cyc_start() and cyc_stop() (raw, including
 * the probe's own overhead; callers subtract a calibrated baseline). */
void cyc_start(void);
uint32_t cyc_stop(void);
const char *cyc_source(void);   /* "sim65", "mos-sim", "via6522@c400", "none" */

/* Current 6502 hardware stack pointer (S), or 0 when not meaningful. */
#if defined(__mos__)
__attribute__((noinline))
#endif
uint8_t hw_sp(void);
/* Current compiler soft-stack pointer (cc65 c_sp, LLVM-MOS __rc0/1), or 0.
 * NOTE: LLVM-MOS statically allocates frames of non-recursive functions, so
 * its soft-stack usage is legitimately near zero; that is a real difference,
 * not a measurement error. */
uint8_t *sw_sp(void);
/* Nonzero when page 1 and the soft-stack region may be painted. */
extern const uint8_t plat_can_paint;

/* Apple II result mailbox at $0300 (no-ops elsewhere). See docs/architecture/test-mailbox.md */
void mbox_begin(uint8_t toolchain_id);
void mbox_result(uint8_t kernel, uint8_t impl, uint16_t cksum, uint32_t cycles,
                 uint8_t hw_stack, uint16_t sw_stack);
void mbox_end(uint8_t fails);
/* Timing mark: a write the MAME harness timestamps with a write tap
 * (exact emulated cycles even when the VIA T2 window overflows). */
void mbox_mark(uint8_t v);

#endif
