/* maux SDK: the Wozix transport for the owned async A2CoGS FIFO service
 * (A2-1384 Phase B). cogs.h is the service; this is the only part that
 * touches the bus, and the only part that cannot be exercised on the host.
 *
 * The port I/O uses slot-bound constant-address helpers (`lda $C0n0`..): a
 * read of DATA pops the card's FIFO, so it must be exactly one bus read; no
 * indexed or computed DATA access is emitted. No ISR touches the leased CoGS
 * slot (cogs-abi.md), so send/recv no longer mask interrupts; the first send
 * and the first send after a failure resynchronize the card's frame parser
 * (CONTROL bit 3 then bit 2, wait for SYNC). Receive is resumable in <=128 B
 * chunks per call, so cogs_aq_poll()/interactive I/O stays bounded on a long
 * frame. The whole contract is os/maux/direct/drv/cogs-abi.md.
 *
 * The lease is a PID-owned file at COGS_PORT_LEASE (or port->lease): open
 * with O_CREAT|O_EXCL under a short-lived `<lease>.rlk` reclaim lock, write
 * our decimal pid, and reclaim a stale/empty lease whose owner is dead (a
 * live foreign owner returns EBUSY). Release unlinks the lease only if it
 * still records our pid, so a stale-read breaker can never remove another
 * owner's lease. cogs_port_break_lease() remains the operator escape hatch.
 * Choose the lease path in /etc/rc or by setting port->lease; the default
 * lives beside the other run-time state (netd's /var/run). */
#ifndef _MAUX_COGS_PORT_H
#define _MAUX_COGS_PORT_H

#include <cogs.h>

#define COGS_PORT_LEASE "/var/run/cogs.lck"

struct cogs_slot_ops;

struct cogs_port {
    unsigned char slot;     /* 1..7, the card's slot */
    unsigned char clean;    /* the parser has been resynchronized this session */
    const char *lease;      /* the lease file, or 0 for COGS_PORT_LEASE */
    const struct cogs_slot_ops *ops;  /* slot-bound constant-address ops */
    unsigned char rx_stage; /* 0 idle, 1 frame header, 2 payload */
    unsigned char rx_have;  /* header bytes collected (0..3) */
    unsigned char rx_op;    /* opcode of the frame being received */
    unsigned char rx_hdr[3];
    unsigned rx_len;        /* payload length of the frame being received */
    unsigned rx_off;        /* payload bytes consumed so far */
    unsigned rx_cap;        /* caller payload cap when the frame started */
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
