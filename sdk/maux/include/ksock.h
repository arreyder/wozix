/* Sockets on the machine's network chip (A2-982): kernel descriptors, moved by the socket
 * driver in /lib/drv straight between the chip and the caller's memory. Direct-boot kernel
 * patch 0015. netd stays the control plane: addresses, names and the serial fallback.
 *
 * ksock_open() returns a descriptor for read(), write(), close() and poll(). It does not
 * wait for a TCP connection: poll() for POLLOUT, or just write, which waits. read() returns
 * what has arrived, up to 512 bytes a call for TCP (one whole datagram for UDP, up to
 * 2048 bytes with the W5100 driver); 0 = the peer closed. A UDP write is one datagram
 * (2048 bytes at most with that driver, refused whole past it), a read takes one and
 * drops what does not fit, and a write after a read replies to the datagram's sender.
 * Older w5100.drv builds cap a UDP datagram at 255 bytes and reply only to the peer
 * given at open; spflash's chunked mode (128-byte chunks, fixed source port) exists
 * for those. O_NONBLOCK works. The
 * descriptor closes with the process, and a TCP connection with it gets its FIN.
 *
 * ksock_listen() returns a listening descriptor: poll() reports POLLIN when a connection
 * waits, and ksock_accept() returns it on a new descriptor. accept waits unless the listener
 * is O_NONBLOCK (EAGAIN). There is no queue: each connection takes one of the chip's four
 * sockets and the listener takes another, so with a listener at most three connections are
 * open and listening, and a fourth leaves the listener deaf until a socket is free (clients
 * are refused meanwhile).
 *
 * ENODEV: no socket driver, or no chip. ENOSYS: a CoGS, whose driver has no sockets yet.
 * EMFILE: all four sockets (or descriptors) in use.
 * A connection refused or timed out reads and writes as EIO; ksock_status() tells which. */
#ifndef MAUX_KSOCK_H
#define MAUX_KSOCK_H

#define KSOCK_TCP 1
#define KSOCK_UDP 2
/* A2-1613: raw IPv4 on the chip (W5100 Sn_MR_IPRAW = 3, Sn_PROTO = 1 ICMP).
 * A write carries a bare ICMP message (the chip builds the IP header); a
 * read returns the IP payload (the ICMP message): the driver strips the
 * chip's 6-byte [peer IP][length] RX header (A2-1636). */
#define KSOCK_IPRAW 3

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
int ksock_listen(unsigned port);
int ksock_accept(int fd);

/* A2-3525: quota-aware direct listeners.  These require the kernel
 * NETOP_LISTEN_Q/ACCEPT_NOARM/ARM/DISARM/QUOTA operations; older
 * kernels return EINVAL (or ENOSYS).  ksock_listen_quota() creates a
 * listener that starts deaf (no physical socket), claims reserve
 * physical sockets (0..3) in OFT_REFNUM, and never auto-arms.  The
 * kernel-serialized ksock_arm() counts every OFT_SOCK entry and refuses
 * with ENFILE when count + reserve > 4; ksock_disarm() closes the
 * listener's physical socket while keeping its OFT/descriptor, and
 * maux_ksock_try_accept_noarm() transfers a waiting connection without
 * re-arming.  Existing ksock_listen()/ksock_accept() retain legacy
 * auto-arm behavior. */
int ksock_listen_quota(unsigned port, unsigned reserve);
int ksock_set_reserve(int fd, unsigned reserve);
int ksock_arm(int fd);
int ksock_disarm(int fd);
int maux_ksock_try_accept_noarm(int fd);
int ksock_accept_noarm(int fd);
int ksock_listen_reserved(unsigned port, unsigned reserve);

#endif
