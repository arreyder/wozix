/* net_listen.c -- maux SDK inbound TCP listeners (M6 inetd/telnetd).
 *
 * Separate object so non-callers link 0 extra bytes; reuses net.c's
 * xact()/status_error() exactly like every other command (zero new syscalls,
 * zero kernel bytes).
 *
 * Wire contract (internal/netgw/gateway.go):
 *   LISTEN 'L' payload = 2-byte little-endian port (0 = ephemeral).
 *          reply [StSuccess, listenerID, portLo, portHi] or [status].
 *   ACCEPT 'A' conn = listenerID. reply [StSuccess, newConnID] on success;
 *          [StSuccess, 0] when nothing is queued (non-fatal).
 *   CLOSE  'C' conn = listenerID closes the listener + queued sockets.
 */
#include <errno.h>
#include <unistd.h>

#include "internal.h"
#include "../include/ksock.h"
#include "../include/net.h"

#define NL_ST_OK 1


int net_listen(unsigned int port, unsigned int *actual_port)
{
    unsigned char p[2];
    const unsigned char *reply;
    int n;

    if (maux_chip_open && port) {
        int fd = maux_chip_open(0, port, 0);
        if (fd != MAUX_CHIP_FALLBACK) {
            if (fd < 0)
                return -1;
            if (actual_port)
                *actual_port = port;
            return NET_FD(fd);
        }
    }
    /* port is 16-bit on both toolchains, so masking is the whole of it. */
    p[0] = (unsigned char)(port & 0xFFu);
    p[1] = (unsigned char)((port >> 8) & 0xFFu);
    if (maux_xact('L', 0, p, 2) < 0)
        return maux_status_error();
    if (maux_lasterr() != NL_ST_OK)
        return maux_status_error();
    n = maux_net_reply(&reply);
    if (n < 3) {
        errno = EIO;
        return -1;
    }
    if (actual_port)
        *actual_port = (unsigned int)reply[1] | ((unsigned int)reply[2] << 8);
    return (int)reply[0];               /* listener id */
}

/* A2-3525: quota-aware chip listener, with the same gateway fallback as
 * net_listen() for multi-service/legacy requests that do not claim a chip
 * reservation.  The gateway ignores reserve; --direct rejects non-chip ids. */
int net_listen_quota(unsigned int port, unsigned int reserve,
                     unsigned int *actual_port)
{
    if (reserve > 3u) {
        errno = EINVAL;
        return -1;
    }
    if (maux_chip_listen && port) {
        int fd = maux_chip_listen(port, reserve);
        if (fd != MAUX_CHIP_FALLBACK) {
            if (fd < 0)
                return -1;
            if (actual_port)
                *actual_port = port;
            return NET_FD(fd);
        }
    }
    return net_listen(port, actual_port);
}

int net_listen_reserved(unsigned int port, unsigned int reserve,
                        unsigned int *actual_port)
{
    return net_listen_quota(port, reserve, actual_port);
}

int net_listen_set_reserve(unsigned int listener_id, unsigned int reserve)
{
    if (NET_IS_CHIP(listener_id))
        return ksock_set_reserve(NET_FD(listener_id), reserve);
    if (reserve > 3u) {
        errno = EINVAL;
        return -1;
    }
    return 0;                   /* gateway has no chip reservation */
}

int net_listen_arm(unsigned int listener_id)
{
    if (NET_IS_CHIP(listener_id))
        return ksock_arm(NET_FD(listener_id));
    return 0;                   /* gateway listeners cannot arm */
}

int net_listen_disarm(unsigned int listener_id)
{
    if (NET_IS_CHIP(listener_id))
        return ksock_disarm(NET_FD(listener_id));
    return 0;
}

int net_accept_noarm(unsigned int listener_id)
{
    if (NET_IS_CHIP(listener_id)) {
        int fd = NET_FD(listener_id);
        int n = maux_ksock_try_accept_noarm(fd);
        if (n >= 0)
            return NET_FD(n);
        return errno == EAGAIN && !maux_nb_get(fd) ? 0 : -1;
    }
    return net_accept(listener_id);
}

int net_accept(unsigned int listener_id)
{
    const unsigned char *reply;
    int n;

    if (NET_IS_CHIP(listener_id)) {
        int fd = NET_FD(listener_id);
        n = maux_ksock_try_accept(fd);
        if (n >= 0)
            return NET_FD(n);
        return errno == EAGAIN && !maux_nb_get(fd) ? 0 : -1;
    }
    if (listener_id == 0 || listener_id > 255) {
        errno = EINVAL;
        return -1;
    }
    if (maux_xact('A', (unsigned char)listener_id, 0, 0) < 0)
        return maux_status_error();
    if (maux_lasterr() != NL_ST_OK)
        return maux_status_error();
    n = maux_net_reply(&reply);
    if (n < 1) {
        errno = EIO;
        return -1;
    }
    if (!reply[0] && maux_sock_nonblock((unsigned char)listener_id, -1)) {
        errno = EAGAIN;                 /* A2-961: O_NONBLOCK and nothing queued */
        return -1;
    }
    return (int)reply[0];               /* new conn id, 0 = nothing queued */
}

int net_listen_close(unsigned int listener_id)
{
    if (NET_IS_CHIP(listener_id))
        return close(NET_FD(listener_id));
    if (listener_id == 0 || listener_id > 255) {
        errno = EINVAL;
        return -1;
    }
    maux_sock_nonblock((unsigned char)listener_id, 0);
    if (maux_xact('C', (unsigned char)listener_id, 0, 0) < 0)
        return maux_status_error();
    if (maux_lasterr() != NL_ST_OK)
        return maux_status_error();
    return 0;
}

/* inetd.c: make an accepted connID (or a listener id) the active connection so
 * net_read/net_write/net_poll/net_close operate on it. */
void net_set_conn(unsigned int id)
{
    maux_set_conn(id);
}

unsigned int net_get_conn(void)
{
    return (unsigned int)maux_get_conn();
}

/* inetd.c: poll one id without disturbing the caller's notion of the active
 * conn (restores it afterwards). Returns the POLL_* bits, or -1. */
int net_listen_poll(unsigned int id)
{
    unsigned prev = maux_get_conn();
    int r;
    maux_set_conn(id);
    r = net_poll();
    maux_set_conn(prev);
    return r;
}
