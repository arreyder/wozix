/* A2-1397: shared CoGS session discovery for the Phase C callers.
 *
 * The Phase B service (cogs_async.c) owns one session over the card's two
 * FIFOs; every caller has to find the slot, bind the port and open that
 * session first. cogsfetch.c spelled the sequence out for itself; the
 * Phase C callers (httpget, the resolver's RESOLVE backend, the RANDOM
 * helper) share this one instead.
 *
 * Discovery order is the documented one:
 *   1. SYS_KSTAT op 3 (maux_kstat_hw): a resident cogs.drv IS the
 *      capability, so no probe touches a card;
 *   2. on an ENOSYS kernel, the read-only presence test per slot (bind
 *      reads ID/VERSION/STATUS only, writes nothing), cogsctl's idiom;
 *   3. no card: ENODEV, the caller's cue to fall back.
 *
 * LLVM-MOS only: it links the port layer's inline asm (MAUX_LLVM_ONLY_C).
 */
#ifdef __CC65__
#error "cogs_open.c is LLVM-MOS only (Makefile: MAUX_LLVM_ONLY_C)"
#endif

#include <errno.h>
#include <string.h>

#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>
#ifdef COGS_LC
/* A2-1397: a flat-constrained caller (httpget) links LC copies of this
 * engine (.lc.text at $D000, link-lc.ld) because its flat region cannot
 * hold it; noinline keeps LTO from copying an LC body into a flat caller.
 * The plain build into libmaux.a is unchanged. */
#pragma clang attribute push(__attribute__((section(".lc.text"), noinline)), apply_to = function)
#endif

int cogs_open_default(struct cogs_aq *aq, struct cogs_port *port,
                      unsigned char slot_hint)
{
    static const unsigned char scan[7] = { 6, 3, 1, 2, 4, 5, 7 };
    unsigned char slot = slot_hint;

    if (!aq || !port) {
        errno = EINVAL;
        return -1;
    }
    /* A2-1492: every caller treats this as a fresh-session entry point
     * (close first, then reopen), so zero the session struct here. A
     * stack-resident aq (top.c) otherwise starts as garbage whose
     * state byte is != COGS_AQ_CLOSED and cogs_aq_open reports a false
     * EBUSY ("FIFO leased") before the lease is ever attempted. */
    memset(aq, 0, sizeof *aq);
    if (slot == 0) {
        struct maux_kstat_hw hw;

        if (maux_kstat_hw(&hw) == 0) {
            int s;
            if (!maux_hw_has(&hw, MAUX_CAP_COGS)) {
                errno = ENODEV;
                return -1;
            }
            s = maux_hw_slot_of(&hw, MAUX_HW_SLOT_COGS);
            if (s <= 0 || s > 7) {
                errno = ENODEV;
                return -1;
            }
            slot = (unsigned char)s;
        } else if (errno == ENOSYS) {
            unsigned i;
            for (i = 0; i < 7; i++) {
                if (cogs_port_bind(port, scan[i]) == 0) {
                    slot = scan[i];
                    break;
                }
            }
            if (slot == 0) {
                errno = ENODEV;
                return -1;
            }
        } else {
            return -1;              /* a real syscall failure */
        }
    }
    if (cogs_port_bind(port, slot) != 0)
        return -1;                  /* ENODEV: nothing answers as a CoGS */
    port->lease = 0;
    /* A2-1499: cogs_aq_open() keeps the pointer it is given, so hand it
     * the program-lifetime xport, never a stack copy. */
    return cogs_aq_open(aq, cogs_port_xport_default(), port);
}

#ifdef COGS_LC
#pragma clang attribute pop
#endif
