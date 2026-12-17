/* maux SDK: the Wozix transport for the owned async A2CoGS FIFO service
 * (A2-1384 Phase B). cogs.h is the service; this is the only part that
 * touches the bus, and the only part that cannot be exercised on the host.
 *
 * The port I/O is cogsctl's own proven idiom (apps/maux/cogsctl.c): every
 * access has a constant address in its instruction -- a read of DATA pops the
 * card's FIFO, so it must be exactly one bus read -- a round trip is
 * interrupt-masked, and the first send and the first send after a failure
 * resynchronize the card's frame parser (CONTROL bit 3 then bit 2, wait for
 * SYNC). The whole contract is os/maux/direct/drv/cogs-abi.md.
 *
 * The lease is an atomic file: open(O_CREAT|O_EXCL) is the one
 * whole-operation test the VFS gives a process, so the first opener
 * creates COGS_PORT_LEASE and every later opener gets EEXIST -> EBUSY.
 * (A2-1492: this was a mkdir lease until the tmpfs /var/run could not
 * create directories at all and no leased session could open.)
 * Released by cogs_aq_close(). A process that dies with the lease held
 * leaves the file behind; cogs_port_break_lease() is the operator/tool escape
 * hatch, exactly like `cogsctl resync` for a stuck parser. Choose the lease
 * path in /etc/rc or by setting port->lease; the default lives beside the
 * other run-time state (netd's /var/run). */
#ifndef _MAUX_COGS_PORT_H
#define _MAUX_COGS_PORT_H

#include <cogs.h>

#define COGS_PORT_LEASE "/var/run/cogs.lck"

struct cogs_port {
    unsigned char slot;     /* 1..7, the card's slot */
    unsigned char clean;    /* the parser has been resynchronized this session */
    const char *lease;      /* the lease file, or 0 for COGS_PORT_LEASE */
};

/* Find a card in `slot` (1..7) with the Technical Reference's read-only
 * presence test. 0, or -1 with errno ENODEV: nothing answers as a CoGS. */
int cogs_port_bind(struct cogs_port *p, unsigned char slot);

/* Fill `x` with this port's operations. 0, or -1/EINVAL. */
int cogs_port_xport(struct cogs_aq_xport *x, struct cogs_port *p);

/* A2-1499: the program-lifetime xport. cogs_aq_open() keeps the pointer
 * it is given, so a caller must never hand it a stack copy; this returns
 * the stable instance. */
const struct cogs_aq_xport *cogs_port_xport_default(void);

/* A2-1397: bind a slot and open one session in a single call, the shared
 * discovery path for the Phase C callers (httpget, the resolver backend,
 * the random helper). slot_hint 0 uses the SYS_KSTAT op-3 map (ENOSYS:
 * the read-only presence scan); a nonzero hint wins outright. 0, or -1
 * with errno ENODEV/EBUSY. cogs_aq_close() releases the lease. */
int cogs_open_default(struct cogs_aq *aq, struct cogs_port *port,
                      unsigned char slot_hint);

/* Remove a lease left behind by a killed process. 0, or -1/errno. */
int cogs_port_break_lease(struct cogs_port *p);

#endif
