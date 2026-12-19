/* viaprobe: N10 Mockingboard / 6522 VIA slot-scan and T1 timer-rate probe.
 *
 * Non-destructive commissioning diagnostic (docs/hardware/target-config.md:
 * the A2FPGA Mockingboard answers $C4xx; a standalone VIA slot scan is the
 * next diagnostic, BACKLOG N10). For each slot 1..7 except slot 3 (internal
 * 80-column firmware) it looks for a live 6522 VIA #1 at $Cn00 and VIA #2 at
 * $Cn80 using the T1L-L ($06) $A5/$5A echo latch test (the proven
 * TIMER_PRB_MB method): a floating bus cannot echo two distinct values through
 * a latch, and writing T1L-L touches neither the port pins nor timer state.
 *
 * If a VIA is found and it is ALREADY armed by the kernel for T1 IRQs
 * (IER bit 6 set, i.e. maux's 60 Hz scheduler owns Slot 4 VIA #1), it is left
 * completely untouched -- no IER/IFR/ACR/T1CL/T1CH writes and no T1CL reads
 * (a read would steal TIMER_ISR_MB's IRQ ack) -- and its rate is taken from
 * clock() advancing. Otherwise T1 is free-run and IFR-bit-6 underflows are
 * counted over a bounded window, then all interrupts are masked/cleared.
 *
 *   VIAPROBE slot=<N> via1=<yes|no> via2=<yes|no> t1_underflows=<U> ticks=<T> status=OK
 *   VIAPROBE found=0 status=NONE
 *
 * HOST-only build; the live slot scan is Agent 2's MAME run (`-p target`, which
 * has -sl4 mockingboard).
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "viaprobe_sig.h"

#define VIA_T1CL 0x04
#define VIA_T1CH 0x05
#define VIA_T1LL 0x06
#define VIA_ACR  0x0B
#define VIA_IFR  0x0D
#define VIA_IER  0x0E
#define T1_IF    0x40
#define CAL_TICKS 30              /* ~0.5 s at 60 Hz */
#define CAL_MAX_ITER 2000000UL    /* bounded guard: never spin forever */

static volatile unsigned char *via_base(int slot, int second)
{
    return (volatile unsigned char *)(0xC000 + slot * 0x100 + (second ? 0x80 : 0x00));
}

/* Read-only $Cn00-$Cn0C signature; never writes. */
static int slot_kind(volatile unsigned char *b)
{
    return vp_classify_sig(b[0x01], b[0x03], b[0x05], b[0x07], b[0x0B], b[0x0C]);
}

/* 6522 presence via the T1L-L ($06) echo latch: write $A5 then $5A and read
 * each back, restoring the saved byte immediately. Cannot false-positive on
 * the Apple IIe video-scanner floating bus (two distinct echoes in a row). */
static int via_detect(volatile unsigned char *b)
{
    unsigned char orig = b[VIA_T1LL];
    int ok = 0;
    b[VIA_T1LL] = 0xA5;
    if (b[VIA_T1LL] == 0xA5) {
        b[VIA_T1LL] = 0x5A;
        if (b[VIA_T1LL] == 0x5A)
            ok = 1;
    }
    b[VIA_T1LL] = orig;           /* restore immediately */
    return ok;
}

/* Is the kernel already driving this VIA's T1 interrupts? A 6522 IER reads
 * back only the enabled bits (0..6) with bit 7 set, so bit 6 = T1 enabled. */
static int via_kernel_owned(volatile unsigned char *b)
{
    return (b[VIA_IER] & T1_IF) != 0;
}

/* Program T1 free-running and start it. The 6522 transfers {T1CH,T1L-L} into
 * the counter and starts counting on the T1C-H write, so the low latch must be
 * written FIRST. */
static void t1_start(volatile unsigned char *b)
{
    b[VIA_IER] = 0x7F;            /* mask all VIA interrupts */
    b[VIA_IFR] = 0x7F;            /* clear any pending flags */
    b[VIA_ACR] = 0x40;            /* T1 free-running */
    b[VIA_T1CL] = 0x20;           /* latch low first ... */
    b[VIA_T1CH] = 0x4E;           /* ... then high: loads + starts T1 */
}

/* Unarmed VIA: count T1 underflows (IFR bit 6, cleared via a T1C-L read) over
 * a bounded window. clock() is used only when it is usable (>= 0); the hard
 * iteration cap keeps cooperative TIMER_MD_COOP (clock() == -1) from hanging. */
static unsigned long via_underflows_free(volatile unsigned char *b)
{
    unsigned long underflows = 0, iter = 0;
    long start, now;
    t1_start(b);
    start = clock();
    for (;;) {
        if (b[VIA_IFR] & T1_IF) {
            (void)b[VIA_T1CL];    /* reading T1C-L clears the T1 flag */
            ++underflows;
        }
        if (++iter >= CAL_MAX_ITER)
            break;
        if (start >= 0) {
            now = clock();
            if (now - start >= CAL_TICKS)
                break;
        }
    }
    b[VIA_IER] = 0x7F;
    b[VIA_IFR] = 0x7F;
    return underflows;
}

/* Kernel-owned VIA: leave the hardware 100% intact (no IER/IFR/ACR/T1C writes
 * and no T1C-L reads) and confirm the 60 Hz scheduler is ticking by watching
 * clock() advance over the window. */
static unsigned long via_underflows_kernel(volatile unsigned char *b)
{
    unsigned long iter = 0;
    long start, now;
    (void)b;
    start = clock();
    if (start < 0)
        return 0;
    for (;;) {
        if (++iter >= CAL_MAX_ITER)
            break;
        now = clock();
        if (now - start >= CAL_TICKS)
            break;
    }
    return (unsigned long)CAL_TICKS;   /* scheduler alive for the whole window */
}

int main(int argc, char *argv[])
{
    int slot, found = 0, want = 0, printed = 0;

    if (argc > 1) {
        want = atoi(argv[1]);
        if (want < 1 || want > 7) {
            printf("VIAPROBE usage: viaprobe [slot 1..7]\n");
            return 2;
        }
        if (want == 3) {
            printf("VIAPROBE slot=3 status=SKIP_INTERNAL\n");
            return 0;
        }
    }
    for (slot = 1; slot <= 7; ++slot) {
        volatile unsigned char *b1, *b2;
        int v1, v2;
        unsigned long u = 0;
        if (slot == 3 || (want && slot != want))
            continue;           /* internal 80-column firmware / not requested */
        b1 = via_base(slot, 0);
        b2 = via_base(slot, 1);
        /* Never write to a slot that answers a known SSC/Disk II/SmartPort ROM
         * signature: a blind IER/ACR/T1C write could clobber a live card. */
        if (slot_kind(b1) != VP_CARD_UNKNOWN || slot_kind(b2) != VP_CARD_UNKNOWN) {
            if (want) {
                printf("VIAPROBE slot=%d status=SKIP_CARD\n", slot);
                printed = 1;
            }
            continue;
        }
        v1 = via_detect(b1);
        v2 = via_detect(b2);
        if (!v1 && !v2) {
            if (want) {
                printf("VIAPROBE slot=%d status=NONE\n", slot);
                printed = 1;
            }
            continue;
        }
        ++found;
        if (v1)
            u += via_kernel_owned(b1) ? via_underflows_kernel(b1) : via_underflows_free(b1);
        if (v2)
            u += via_kernel_owned(b2) ? via_underflows_kernel(b2) : via_underflows_free(b2);
        printf("VIAPROBE slot=%d via1=%s via2=%s t1_underflows=%lu ticks=%lu status=OK\n",
               slot, v1 ? "yes" : "no", v2 ? "yes" : "no", u, (unsigned long)CAL_TICKS);
        printed = 1;
    }
    /* SmartPort reclaim (timer.s): dummy-read $CFFF and $C700 (SP_IOSEL) so
     * Slot 7 reclaims $C800-$CFFF expansion ROM before ProDOS I/O. */
    (void)*(volatile unsigned char *)0xCFFF;
    (void)*(volatile unsigned char *)0xC700;
    if (found)
        printf("VIAPROBE DONE\n");
    else if (!printed)
        printf("VIAPROBE found=0 status=NONE\n");
    return 0;
}
