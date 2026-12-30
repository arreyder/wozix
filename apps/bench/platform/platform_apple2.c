/* Enhanced Apple IIe under ProDOS 8 (cc65 apple2enh and LLVM-MOS apple2).
 *
 * Timing: Mockingboard 6522 (VIA1) Timer 2 in slot 4 ($C400), clocked by
 * the CPU's phi2, so it counts CPU cycles on MAME and on real hardware
 * (A2FPGA Mockingboard). T2 is 16-bit one-shot; a measurement that passes
 * zero sets IFR bit 5 and is reported as CYC_OVF rather than wrapped.
 * Presence is detected with a two-value latch echo on T1L (a single $FF
 * readback passes on a floating bus).
 *
 * Mailbox: $0300-$037F, layout in docs/architecture/test-mailbox.md.
 */
#include <stdint.h>
#include "platform.h"

#if defined(__CC65__)
#include <conio.h>
#define PUTC(c) cputc(c)
#else
#include <stdio.h>
#define PUTC(c) putchar(c)
#endif

#define VIA ((volatile uint8_t *)0xC400)
#define T1LL 6
#define T2CL 8
#define T2CH 9
#define IFR 13
#define MBOX ((volatile uint8_t *)0x0300)
#define KBD (*(volatile uint8_t *)0xC000)
#define KBDSTRB (*(volatile uint8_t *)0xC010)

const uint8_t plat_can_paint = 1;
static uint8_t have_via;
static uint8_t nres;

void plat_init(void)
{
    uint8_t a, b;
#if defined(__CC65__)
    clrscr();
#else
    /* Monitor HOME ($FC58): uses only $20-$2B zero page, clear of LLVM-MOS's
     * $60+ allocation (mos-platform/apple2/lib/link.ld). */
    __asm__ volatile("jsr $FC58" ::: "a", "x", "y", "p");
#endif
    VIA[T1LL] = 0xA5;
    a = VIA[T1LL];
    VIA[T1LL] = 0x5A;
    b = VIA[T1LL];
    have_via = (a == 0xA5 && b == 0x5A);
}

void plat_putc(char c) { PUTC(c); }

void plat_nl(void)
{
#if defined(__CC65__)
    cputc('\r');
    cputc('\n');
#else
    putchar('\n');
#endif
}

/* Leave the results on screen: ProDOS QUIT would clear it. A keypress
 * returns to ProDOS. */
void plat_exit(uint8_t fails)
{
    (void)fails;
    KBDSTRB = 0;
    while (!(KBD & 0x80))
        ;
    KBDSTRB = 0;
}

void cyc_start(void)
{
    if (!have_via)
        return;
    VIA[T2CL] = 0xFF;
    VIA[T2CH] = 0xFF; /* loads counter, starts, clears IFR bit 5 */
}

uint32_t cyc_stop(void)
{
    uint8_t h1, l, h2, ifr;
    if (!have_via)
        return CYC_NA;
    ifr = VIA[IFR]; /* read before T2CL (reading T2CL clears bit 5) */
    do {
        h1 = VIA[T2CH];
        l = VIA[T2CL];
        h2 = VIA[T2CH];
    } while (h1 != h2);
    if (ifr & 0x20)
        return CYC_OVF;
    return 0xFFFFul - (((uint16_t)h1 << 8) | l);
}

const char *cyc_source(void) { return have_via ? "via6522@c400" : "none"; }

void mbox_begin(uint8_t toolchain_id)
{
    uint8_t i;
    for (i = 0; i < 128; i++)
        MBOX[i] = 0;
    MBOX[0] = 'A';
    MBOX[1] = '2';
    MBOX[2] = 'L';
    MBOX[3] = 'B';
    MBOX[4] = 1; /* running */
    MBOX[7] = toolchain_id;
    nres = 0;
}

void mbox_result(uint8_t kernel, uint8_t impl, uint16_t ck, uint32_t cyc,
                 uint8_t hs, uint16_t ss)
{
    volatile uint8_t *e;
    if (nres >= 10)
        return;
    e = MBOX + 8 + 12 * nres;
    e[0] = kernel;
    e[1] = impl;
    e[2] = (uint8_t)ck;
    e[3] = (uint8_t)(ck >> 8);
    e[4] = (uint8_t)cyc;
    e[5] = (uint8_t)(cyc >> 8);
    e[6] = (uint8_t)(cyc >> 16);
    e[7] = (uint8_t)(cyc >> 24);
    e[8] = hs;
    e[9] = (uint8_t)ss;
    e[10] = (uint8_t)(ss >> 8);
    e[11] = 0;
    MBOX[6] = ++nres;
}

void mbox_mark(uint8_t v) { MBOX[0x7C] = v; }

void mbox_end(uint8_t fails)
{
    MBOX[5] = fails;
    MBOX[4] = 2; /* done */
}
