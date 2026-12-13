/* Sockets on the machine's network chip (A2-982): kernel descriptors, moved by the socket
 * driver in /lib/drv straight between the chip and the caller's memory. Direct-boot kernel
 * patch 0015. netd stays the control plane: addresses, names and the serial fallback.
 *
 * ksock_open() returns a descriptor for read(), write(), close() and poll(). It does not
 * wait for a TCP connection: poll() for POLLOUT, or just write, which waits. read() returns
 * what has arrived, up to 512 bytes a call; 0 = the peer closed. A UDP write is one datagram
 * (512 bytes at most), a read takes one and drops what does not fit. O_NONBLOCK works. The
 * descriptor closes with the process, and a TCP connection with it gets its FIN.
 *
 * ENODEV: no socket driver, or no chip. EMFILE: all four sockets (or descriptors) in use.
 * A connection refused or timed out reads and writes as EIO; ksock_status() tells which. */
#ifndef MAUX_KSOCK_H
#define MAUX_KSOCK_H

#define KSOCK_TCP 1
#define KSOCK_UDP 2

/* ksock_status() */
#define KSOCK_IN    0x01        /* a read would not wait */
#define KSOCK_OUT   0x02        /* a write would not wait */
#define KSOCK_HUP   0x04        /* the peer has closed */
#define KSOCK_ERR   0x08        /* the connection failed */
#define KSOCK_CONN  0x10        /* connected */
#define KSOCK_TIMEO 0x20        /* ... failed by timing out */

/* addr: the peer's IPv4 address, four bytes as on the wire. lport 0 picks a port. */
int ksock_open(int type, const unsigned char *addr, unsigned port, unsigned lport);
int ksock_status(int fd);

#endif
