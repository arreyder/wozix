/* ksockcli.h -- a client on a chip socket (A2-992), for the tools that also speak netd and
 * the gateway: httpget and nc. Include <errno.h>, <ksock.h>, <kstat.h>, <maux.h>,
 * <unistd.h> and netd_ipc.h (for ip4_parse_dotted) first. No poll() and no strerror(): they
 * are 4 KB. A hostname goes through the shared resolver's chip path (A2-1374:
 * /etc/hosts + /etc/resolv.conf DNS over this chip); names it cannot place on a chip keep
 * KC_NONE, so net.c's existing gateway fallback is unchanged. */
#ifndef KSOCKCLI_H
#define KSOCKCLI_H

#include "../../sdk/maux/include/resolve.h"

#define KC_NONE (-2)            /* no chip socket for this one: take the old path */
#define KC_WAIT 1800UL          /* ticks (30 s) to connect, or for the peer to speak */

static unsigned long kc_now(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) ? 0 : t.ticks;
}

/* A socket to a dotted IPv4 host or a name the shared resolver can place on
 * the chip; a TCP one is connected on return. The descriptor; KC_NONE when the
 * host is a name with no chip answer, or there is no chip, driver or kernel for
 * it; -1 with errno when the chip tried and failed. */
static int kc_open(int type, const char *host, unsigned port)
{
    ip4_addr a;
    unsigned char ip[4];
    unsigned long end;
    int fd, st;

    if (!ip4_parse_dotted(host, &a) && maux_resolve_chip(host, &a) != 0)
        return KC_NONE;
    ip[0] = (unsigned char)(a >> 24);
    ip[1] = (unsigned char)(a >> 16);
    ip[2] = (unsigned char)(a >> 8);
    ip[3] = (unsigned char)a;
    fd = ksock_open(type, ip, port, 0);
    if (fd < 0)
        return errno == ENODEV || errno == ENOSYS || errno == EINVAL ? KC_NONE : -1;
    if (type != KSOCK_TCP)
        return fd;
    end = kc_now() + KC_WAIT;
    for (;;) {
        st = ksock_status(fd);
        if (st >= 0 && !(st & KSOCK_ERR) && (st & (KSOCK_CONN | KSOCK_HUP)))
            return fd;
        if (st < 0 || (st & KSOCK_ERR) || kc_now() >= end)
            break;
        (void)maux_poll(0, kc_now() + 2);
    }
    st = st >= 0 && (st & KSOCK_ERR) && !(st & KSOCK_TIMEO) ? ECONNREFUSED : ETIMEDOUT;
    close(fd);
    errno = st;
    return -1;
}

/* What comes next, 0 at the end of the stream; -1 and errno after KC_WAIT of silence or a
 * failure. */
static int kc_read(int fd, void *buf, unsigned n)
{
    int r = maux_poll((unsigned char)(1u << fd), kc_now() + KC_WAIT);
    if (r <= 0) {
        if (!r)
            errno = ETIMEDOUT;
        return -1;
    }
    return (int)read(fd, buf, n);
}

#endif
