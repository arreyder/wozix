/* maux SDK: network access through a coprocessor (docs/architecture/
 * networking.md). The API speaks the FujiNet network-device protocol --
 * OPEN with a devicespec ("N:HTTPS://host/path"), STATUS (bytes waiting,
 * connected, error), READ, WRITE, CLOSE -- so the 6502 never does TCP,
 * TLS or HTTP itself.
 *
 * Transport today: the serial gateway (cmd/a2netgw on the Linux host),
 * over a Super Serial Card driven directly (polled 6551, slot from the
 * environment variable NETSSC, default 2), A2MON's CRC framing. A real
 * FujiNet over SmartPort is the intended second transport, same commands;
 * not implemented (needs a maux SmartPort driver and hardware).
 *
 * PROTOTYPE LIMITS, stated plainly: the transport polls the 6551 with
 * interrupts masked for each request/reply exchange (up to ~0.3 s at 9600
 * baud), stalling maux's scheduler for that long; it bypasses maux's own
 * serial driver (which would claim the card on real hardware); one channel
 * (N1:) per process; GET only. Errors: -1 with errno, and net_error() gives
 * the FujiNet status code (136 end of file, 170 not found, 165 bad
 * devicespec, 200 connection refused, ...). */
#ifndef MAUX_NET_H
#define MAUX_NET_H

struct net_status {
    unsigned avail;             /* bytes waiting (<= 65535) */
    unsigned char connected;
    unsigned char error;        /* FujiNet status code; 1 = success, 136 = EOF */
};

int net_open(const char *devicespec);       /* "N:HTTP://..." or a bare URL */
int net_status(struct net_status *st);
int net_read(void *buf, unsigned n);        /* bytes read, 0 at end, -1 on error */
int net_write(const void *buf, unsigned n);
int net_close(void);
unsigned char net_error(void);
unsigned long net_frames(void);             /* request frames sent (incl. retries) */
#endif
