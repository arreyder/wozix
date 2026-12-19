/* net_ping.c -- maux SDK reachability probe (M6 ping).
 *
 * Separate object so non-callers link 0 extra bytes; reuses net.c's
 * xact()/status_error() like every other command (zero new syscalls, zero
 * kernel bytes). The gateway probes only when AllowPing is set.
 *
 * Wire contract (internal/netgw/gateway.go CmdPing):
 *   'G' payload = ASCII "host:port" (TCP connect) or bare "host" (real
 *   unprivileged IPv4 ICMP Echo). The wire reply is
 *   [StSuccess, rttLo, rttHi] for a TCP probe and
 *   [StSuccess, rttLo, rttHi, ip0, ip1, ip2, ip3] for ICMP (the 3-byte
 *   prefix is backward compatible), or [status].
 *
 * maux_net_reply() (net.c) already strips StSuccess, so `reply` below starts
 * at rttLo: reply[0]=rttLo, reply[1]=rttHi, reply[2..5]=ip0..ip3 (A2-678).
 */
#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "internal.h"
#include "../include/ksock.h"
#include "../include/kstat.h"
#include "../include/net.h"

#define NP_ST_OK 1

int net_ping(const char *hostport, unsigned int *rtt_ms)
{
    return net_ping_ex(hostport, rtt_ms, 0, 0);
}

int net_ping_ex(const char *spec, unsigned int *rtt_ms,
                unsigned char *ip4, int *has_ip)
{
    const unsigned char *reply;
    unsigned int n;
    int len;

    if (has_ip)
        *has_ip = 0;
    if (!spec || !*spec) {
        errno = EINVAL;
        return -1;
    }
    n = (unsigned int)strlen(spec);
    if (n == 0 || n > 191) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (maux_xact('G', 0, spec, (unsigned char)n) < 0)
        return maux_status_error();
    if (maux_lasterr() != NP_ST_OK)
        return maux_status_error();
    len = maux_net_reply(&reply);
    if (len >= 2 && rtt_ms)
        *rtt_ms = (unsigned int)reply[0] | ((unsigned int)reply[1] << 8);
    if (len >= 6 && ip4 && has_ip) {
        ip4[0] = reply[2];
        ip4[1] = reply[3];
        ip4[2] = reply[4];
        ip4[3] = reply[5];
        *has_ip = 1;
    }
    return 0;
}

/* A2-1249: TCP connect probe on the socket chip itself (A2-982's ksock).
 *
 * The serial gateway must not be the silent fallback on a machine whose
 * chip is present: a2netgw frames on the SSC stomp a live serial console.
 * Callers with a literal IPv4:port probe the chip instead: open a TCP
 * socket, wait for the connection on the tick clock, and close it. Returns
 * 0 and a millisecond round trip, or -1 with errno: ENODEV/ENOSYS (no
 * socket driver or no chip), ETIMEDOUT (no answer), or ECONNREFUSED (RST).
 * A connect inside one 60 Hz tick reports 0 ms: the chip has no finer
 * clock, and the chip itself uses no new syscalls (0 kernel bytes). */
int net_ping_chip(const unsigned char *ip, unsigned port, unsigned timeout,
                  unsigned int *rtt_ms)
{
    struct maux_tickinfo tick;
    unsigned long t0;
    int fd, st, saved;

    fd = ksock_open(KSOCK_TCP, ip, port, 0);
    if (fd < 0)
        return -1;
    if (maux_tick(&tick) < 0)
        goto failed;
    t0 = tick.ticks;
    for (;;) {
        st = ksock_status(fd);
        if (st < 0)
            goto failed;
        if (st & KSOCK_ERR) {
            saved = (st & KSOCK_TIMEO) ? ETIMEDOUT : ECONNREFUSED;
            close(fd);
            errno = saved;
            return -1;
        }
        if (st & KSOCK_CONN) {
            if (maux_tick(&tick) < 0)
                goto failed;
            close(fd);
            if (rtt_ms)
                *rtt_ms = (unsigned int)((tick.ticks - t0) * 1000UL / 60UL);
            return 0;
        }
        if (maux_tick(&tick) < 0)
            goto failed;
        if (timeout && tick.ticks - t0 >= (unsigned long)timeout) {
            close(fd);
            errno = ETIMEDOUT;
            return -1;
        }
        /* A refused sleep must not cut the wait short: the deadline above
         * still runs on maux_tick, like net.c's reply-scan loop. */
        (void)maux_poll(0, tick.ticks + 2);
    }
failed:
    saved = errno ? errno : EIO;
    close(fd);
    errno = saved;
    return -1;
}
