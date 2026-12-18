/* A2-1397 Phase C: the CoGS backend for the shared resolver (RESOLVE $0B).
 *
 * resolve.c documents the order -- literal, /etc/hosts, chip UDP:53 over
 * ksock, the optional chip backend, the netd/a2netgw gateway -- and left
 * the backend slot empty because no userland entry reached the CoGS
 * driver. The owned async service is that entry: maux_resolve_install_cogs()
 * proves the card with SYS_KSTAT op 3 (a resident cogs.drv IS the
 * capability; ENOSYS falls back to the read-only presence scan) and installs
 * this backend. maux_resolve() then tries the card after its own DNS, before
 * the gateway; on a machine without a card the install returns ENODEV, the
 * slot stays empty and every later step is the old fail-closed path.
 *
 * One call = one owned session = one RESOLVE submit, with the card's own
 * result codes mapped back: NOT_JOINED -> ENETDOWN, DNS_FAIL -> ENOENT.
 * The session is released on every path, error included.
 *
 * LLVM-MOS only (the port layer's inline asm; Makefile MAUX_LLVM_ONLY_C).
 */
#ifdef __CC65__
#error "resolve_cogs.c is LLVM-MOS only (Makefile: MAUX_LLVM_ONLY_C)"
#endif

#include <errno.h>
#include <string.h>

#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>
#include <maux.h>
#include <offload.h>
#include <resolve.h>

static void tick_wait(void)
{
    struct maux_tickinfo tick;

    if (maux_tick(&tick) == 0)
        (void)maux_poll(0, tick.ticks + 6);
}

/* The installed backend: one open session, one transaction (the helper
 * closes the session on success and on every failure path). */
static int maux_resolve_cogs(const char *name, ip4_addr *out)
{
    static struct cogs_aq aq;
    static struct cogs_port port;

    if (!maux_offload_enabled())
        return -1;                      /* WOZIX_NO_OFFLOAD: fail closed */
    cogs_aq_close(&aq);                 /* an earlier call may have failed */
    if (cogs_open_default(&aq, &port, 0) != 0)
        return -1;                      /* ENODEV/EBUSY: fail closed */
    return cogs_aq_resolve_once(&aq, name, out, 8000, tick_wait);
}

int maux_resolve_install_cogs(void)
{
    struct maux_kstat_hw hw;

    if (!maux_offload_enabled()) {
        errno = ENODEV;                 /* WOZIX_NO_OFFLOAD: never install */
        return -1;
    }
    if (maux_kstat_hw(&hw) == 0) {
        if (!cogs_aq_resolve_worthwhile(maux_hw_has(&hw, MAUX_CAP_COGS))) {
            errno = ENODEV;
            return -1;
        }
    } else if (errno == ENOSYS) {
        static const unsigned char scan[7] = { 6, 3, 1, 2, 4, 5, 7 };
        struct cogs_port probe;
        unsigned i;
        int found = 0;

        for (i = 0; i < 7 && !found; i++)
            found = cogs_port_bind(&probe, scan[i]) == 0;
        if (!found) {
            errno = ENODEV;
            return -1;
        }
    } else {
        return -1;                      /* a real syscall failure */
    }
    maux_resolve_set_chip_backend(maux_resolve_cogs);
    return 0;
}
