/* maux SDK: network access through a coprocessor (docs/architecture/
 * networking.md). The API speaks the FujiNet network-device protocol --
 * OPEN with a devicespec ("N:HTTPS://host/path"), STATUS (bytes waiting,
 * connected, error), READ, WRITE, CLOSE -- so the 6502 never does TCP,
 * TLS or HTTP itself.
 *
 * Transport: a2netgw v3 over a Super Serial Card detected at boot by
 * maux. The patched play kernel receives via IRQ into /dev/ttya0, and
 * the SDK sleeps while waiting for replies or data. A short line lock
 * serializes individual exchanges, so processes may overlap remote I/O.
 * Enable the SSC interrupt jumper. Reserve the card for the gateway.
 *
 * Each process selects one active connection. Gateway IDs are separate from
 * file descriptors. HTTP(S) supports GET. A tcp://host:port URL opens a
 * byte stream. Errors return -1 with errno and, when available, a FujiNet
 * status from net_error(). SmartPort transport is planned. */
#ifndef MAUX_NET_H
#define MAUX_NET_H

struct net_status {
    unsigned avail;             /* gateway byte count, or 0/1 readiness on a chip */
    unsigned char connected;
    unsigned char error;        /* FujiNet status code; 1 = success, 136 = EOF */
};

int net_open(const char *devicespec);       /* "N:HTTP://..." or a bare URL */
/* A2-1399: the KERNEL fd behind the current connection (0-7), for
 * maux_poll(); -1 when none or when it is not a pollable chip
 * connection.  a2xterm needs it to block on the child's PTY and the
 * X11 socket at once without a 60 Hz deadline (a //e with neither an
 * AppleMouse nor a Mockingboard has no timer source, and a
 * deadline-bearing SYS_POLL answers ERR_NOSYS there). */
int net_poll_fd(void);      /* chip fd, or the stream transport's rx fd */
int net_status(struct net_status *st);
int net_read(void *buf, unsigned n);        /* bytes read, 0 at end, -1 on error */
int net_write(const void *buf, unsigned n);  /* TCP bytes queued, 0 if full */
int net_shutdown_write(void);               /* TCP FIN after queued bytes */
int net_poll(void);                         /* readiness bits, or -1 */
#define NET_POLL_IN  0x01
#define NET_POLL_OUT 0x02
#define NET_POLL_HUP 0x04
#define NET_POLL_ERR 0x08
#define NET_POLL_FIN 0x10                          /* queued transmit drained and FIN sent */
#define NET_POLL_NVAL 0x80
/* A2-961: a connection or listener id as a descriptor for poll() (<poll.h>) and fcntl().
 * With O_NONBLOCK, net_read, net_write and net_accept fail EAGAIN where they would wait (or
 * return 0); net_open and the rest are unchanged. */
#define NET_FD_BASE 0x100
#define NET_FD(id) (NET_FD_BASE ^ (int)(id))
#define NET_IS_CHIP(id) (((unsigned)(id) & ~7u) == NET_FD_BASE)
/* Opt in to raw TCP on the network chip. Dotted IPv4 and nonzero listen
 * ports are eligible. Loopback, hostnames, URLs and missing socket drivers
 * retain the gateway. MAUX_NET_BACKEND=netd forces the gateway.
 * Chip connections support full close. Write-side shutdown returns ENOSYS. */
void net_prefer_ksock(int enabled);
/* A2-1253: refuse the a2netgw serial gateway instead of silently falling back
 * to it. net_prefer_ksock(1) sends everything the chip cannot carry -- a
 * hostname, a loopback address, a machine with no chip -- over the gateway on
 * the SSC. A caller sharing that line with a login session (the bench's Slot 2
 * SSC runs getty) calls net_refuse_gateway(1) first: net_open then fails with
 * ENODEV instead of putting a single HDLC frame on the wire. Read by the
 * net_raw.o chip path, so it takes effect only after net_prefer_ksock(1) --
 * with the chip off there is nothing left to open but the gateway. */
void net_refuse_gateway(int refuse);
void net_set_timeout(unsigned ticks);       /* connect/read progress, 0 restores default */
/* Experimental serial reply credits. 1 is the default. A timed-out
 * frame falls back to 1 for retries and subsequent frames. */
int net_set_reply_window(unsigned char credits); /* 1 to 8 wire bytes */
int net_cancel(void);                       /* release connection and resync on next open */
int net_close(void);
/* N13 UDP syslog: fire-and-forget datagram to "host:port" (e.g. logger).
 * Fails closed (EINVAL/ENAMETOOLONG, nothing sent) unless the whole
 * "host:port" NUL datagram fits one 192-byte frame; returns 0 when the
 * gateway accepts it (StSuccess). Separate net_udp.o: non-callers pay 0 B. */
int net_send_udp(const char *hostport, const void *data, unsigned int len);
/* M6 inetd/telnetd inbound TCP listeners (gateway CmdListen/CmdAccept).
 * Separate net_listen.o so non-callers pay 0 B. net_listen(port, &actual)
 * returns a listener id (>= 1) or -1; net_accept(id) returns a new connection
 * id, 0 when nothing is queued (non-fatal), or -1; net_listen_close(id) tears
 * the listener and its queued sockets down. port 0 = OS-assigned ephemeral. */
int net_listen(unsigned int port, unsigned int *actual_port);
int net_accept(unsigned int listener_id);
int net_listen_close(unsigned int listener_id);
/* A2-3525: quota-aware direct listeners.  net_listen_quota(port, reserve,
 * &actual) binds a chip listener without auto-arming; net_listen_set_reserve
 * claims 0..3 physical sockets (OFT_REFNUM), net_listen_arm counts all
 * OFT_SOCK entries before arming (ENFILE when full), net_listen_disarm
 * closes the physical socket while keeping the OFT/fd, and net_accept_noarm
 * transfers a waiting connection without re-arming.  Gateway ids fall back
 * to legacy behavior and never claim a chip reservation. */
int net_listen_quota(unsigned int port, unsigned int reserve,
                     unsigned int *actual_port);
int net_listen_reserved(unsigned int port, unsigned int reserve,
                        unsigned int *actual_port);
int net_listen_set_reserve(unsigned int listener_id, unsigned int reserve);
int net_listen_arm(unsigned int listener_id);
int net_listen_disarm(unsigned int listener_id);
int net_accept_noarm(unsigned int listener_id);
void net_nonblock(unsigned int id, int set);
/* inetd.c: select the active conn (accepted id or listener id) and poll one
 * id without disturbing the active conn. */
void net_set_conn(unsigned int id);
unsigned int net_get_conn(void);
int net_listen_poll(unsigned int id);
/* M6 ping: unprivileged reachability probe through the gateway (CmdPing).
 * Separate net_ping.o so non-callers pay 0 B. Returns 0 and *rtt_ms on a
 * successful probe, or -1 with errno / net_error() set.
 *
 * The spec is sent verbatim: "host:port" is a TCP-connect probe, a bare
 * "host" is a real ICMP Echo the gateway resolves. net_ping_ex also returns
 * the 4 resolved IPv4 bytes (when the reply carries them) via ip4/has_ip. */
int net_ping(const char *hostport, unsigned int *rtt_ms);
int net_ping_ex(const char *spec, unsigned int *rtt_ms,
                unsigned char *ip4, int *has_ip);
/* A2-1249: the same TCP-connect probe on the network chip itself (ksock),
 * for a literal IPv4:port the serial gateway must not carry. Returns 0 and
 * *rtt_ms, or -1 with errno: ENODEV/ENOSYS (no chip), ETIMEDOUT, or
 * ECONNREFUSED. Sub-tick connects report 0 ms. */
int net_ping_chip(const unsigned char *ip, unsigned port, unsigned timeout,
                  unsigned int *rtt_ms);
/* A2-652 hostname resolution through the gateway (CmdResolve). Separate
 * net_resolve.o so non-callers pay 0 B. Fills out with the NUL-separated
 * addresses the gateway returned and returns their count (>= 1); -1 with
 * errno / net_error() set when the lookup fails. /etc/hosts is the caller's
 * first stop, not this object's. */
int net_resolve(const char *name, char *out, unsigned int cap);
unsigned char net_error(void);
unsigned long net_frames(void);             /* request frames sent (incl. retries) */
int net_serial_stats(unsigned *irqs, unsigned *overruns, unsigned *drops);
#endif
