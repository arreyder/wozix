/* maux SDK: network access through a coprocessor (docs/architecture/
 * networking.md). The API speaks the FujiNet network-device protocol --
 * OPEN with a devicespec ("N:HTTPS://host/path"), STATUS (bytes waiting,
 * connected, error), READ, WRITE, CLOSE -- so the 6502 never does TCP,
 * TLS or HTTP itself.
 *
 * Transport: a2netgw v2 over a Super Serial Card detected at boot by
 * maux. The patched play kernel receives via IRQ into /dev/ttya0, and
 * the SDK sleeps while waiting for replies or data. A short line lock
 * serializes individual exchanges, so processes may overlap remote I/O.
 * Enable the SSC interrupt jumper. Reserve the card for the gateway.
 *
 * Each process has one connection through this API, separate from its
 * file descriptors. HTTP(S) supports GET. A tcp://host:port URL opens a
 * byte stream. Errors return -1 with errno and, when available, a FujiNet
 * status from net_error(). SmartPort transport is planned. */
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
int net_write(const void *buf, unsigned n);  /* TCP, possibly a short write */
int net_close(void);
unsigned char net_error(void);
unsigned long net_frames(void);             /* request frames sent (incl. retries) */
int net_serial_stats(unsigned *irqs, unsigned *overruns, unsigned *drops);
#endif
