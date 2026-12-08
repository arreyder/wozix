/* viaprobe: N10 Mockingboard / 6522 VIA slot-scan and T1 timer-rate probe.
 *
 * Non-destructive commissioning diagnostic (docs/hardware/target-config.md:
 * the A2FPGA Mockingboard answers $C4xx; a standalone VIA slot scan is the
 * next diagnostic, BACKLOG N10). For each slot 1..7 except slot 3 (internal
 * 80-column firmware), it looks for a live 6522 VIA #1 at $Cn00 and VIA #2 at
 * $Cn80 by programming T1 free-running and checking that T1C-L decrements
 * across back-to-back reads (a floating bus returns a constant). Every VIA is
 * left with IER = $7F (all interrupts masked) and IFR cleared.
 *
 *   VIAPROBE slot=<N> via1=<yes|no> via2=<yes|no> t1_underflows=<U> ticks=<T> status=OK
 *   VIAPROBE found=0 status=NONE
 *
 * The T1 rate is counted from IFR bit 6 (polled, never the kernel IRQ vector)
 * over a fixed clock() window, so it is safe under maux. HOST-only build; the
 * live slot scan is Agent 2's MAME run (`-p target`, which has -sl4
 * mockingboard).
 *
 * NOTE: this writes to $Cn0B/$Cn0D/$Cn0E on every scanned slot; run it with
 * the other slots empty (the target profile) so it cannot disturb, e.g., an
 * SSC in slot 2.
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "viaprobe_sig.h"

#define VIA_T1CL 0x04
#define VIA_T1CH 0x05
#define VIA_ACR  0x0B
#define VIA_IFR  0x0D
#define VIA_IER  0x0E
#define T1_IF    0x40
#define CAL_TICKS 30            /* ~0.5 s at 60 Hz */

static volatile unsigned char *via_base(int slot, int second)
{
    return (volatile unsigned char *)(0xC000 + slot * 0x100 + (second ? 0x80 : 0x00));
}

/* Read-only $Cn00-$Cn0C signature; never writes. */
static int slot_kind(volatile unsigned char *b)
{
    return vp_classify_sig(b[0x01], b[0x03], b[0x05], b[0x07], b[0x0B], b[0x0C]);
}

/* Program T1 free-running and start it (latch $4E20 = 20,000 cycles). */
static void t1_start(volatile unsigned char *b)
{
    b[VIA_IER] = 0x7F;          /* mask all VIA interrupts */
    b[VIA_IFR] = 0x7F;          /* clear any pending flags */
    b[VIA_ACR] = 0x40;          /* T1 free-running */
    b[VIA_T1CH] = 0x4E;         /* latch high */
    b[VIA_T1CL] = 0x20;         /* latch low; loads + starts T1 */
}

/* A live T1 down-counter changes between reads; a floating bus does not. */
static int via_detect(volatile unsigned char *b)
{
    unsigned char a, c, d, e;
    t1_start(b);
    a = b[VIA_T1CL];
    __asm__ volatile("" ::: "memory");
    c = b[VIA_T1CL];
    __asm__ volatile("" ::: "memory");
    d = b[VIA_T1CL];
    __asm__ volatile("" ::: "memory");
    e = b[VIA_T1CL];
    b[VIA_IER] = 0x7F;
    b[VIA_IFR] = 0x7F;
    return !(a == c && c == d && d == e);
}

/* Count T1 underflows over a clock() window; poll IFR bit 6, clear via T1C-L. */
static unsigned long via_underflows(volatile unsigned char *b)
{
    unsigned long underflows = 0;
    long start, now;
    t1_start(b);
    start = clock();
    do {
        if (b[VIA_IFR] & T1_IF) {
            (void)b[VIA_T1CL];  /* reading T1C-L clears the T1 flag */
            ++underflows;
        }
        now = clock();
    } while ((unsigned long)(now - start) < CAL_TICKS);
    b[VIA_IER] = 0x7F;
    b[VIA_IFR] = 0x7F;
    return underflows;
}

int main(int argc, char *argv[])
{
    int slot, found = 0, want = 0;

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
            if (want)
                printf("VIAPROBE slot=%d status=SKIP_CARD\n", slot);
            continue;
        }
        v1 = via_detect(b1);
        v2 = via_detect(b2);
        if (!v1 && !v2) {
            if (want)
                printf("VIAPROBE slot=%d status=NONE\n", slot);
            continue;
        }
        ++found;
        if (v1)
            u += via_underflows(b1);
        if (v2)
            u += via_underflows(b2);
        printf("VIAPROBE slot=%d via1=%s via2=%s t1_underflows=%lu ticks=%lu status=OK\n",
               slot, v1 ? "yes" : "no", v2 ? "yes" : "no", u, (unsigned long)CAL_TICKS);
    }
    if (!found)
        printf("VIAPROBE found=0 status=NONE\n");
    else
        printf("VIAPROBE DONE\n");
    return 0;
}
