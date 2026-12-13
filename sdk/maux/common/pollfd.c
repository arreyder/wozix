/* poll() (A2-961): <poll.h>. Descriptors 0-7 go to the kernel (SYS_POLL), gateway
 * connections to the gateway through net.c. */
#include <errno.h>
#include <ksock.h>
#include <poll.h>
#include "internal.h"
#include "../include/net.h"

#ifndef __CC65__
/* net.c's, linked only when the program has a connection: else their addresses are 0 */
extern int maux_sock_poll(unsigned char id) MAUX_WEAK;
#endif

#define T_CLOSED 0
#define T_PIPE_R 1
#define T_PIPE_W 2
#define T_READS  3              /* console, serial line: the kernel knows; writes never wait */
#define T_READY  4              /* files, /dev/null, block devices */
#define T_SOCK   5              /* a chip socket: the kernel knows "readable", we ask the rest */

static const unsigned char bit[8] = {1, 2, 4, 8, 16, 32, 64, 128};

static int ticks(unsigned long *out)
{
    static unsigned char tb[5];
    void *parm[1];
    unsigned char e;
    parm[0] = tb;
    if ((e = maux_syscall(SYS_TICK, parm)) != 0)
        return maux_fail(e);
    *out = (unsigned long)tb[1] | ((unsigned long)tb[2] << 8) |
           ((unsigned long)tb[3] << 16) | ((unsigned long)tb[4] << 24);
    return 0;
}

/* SYS_POLL: the ready mask, or -1. *HUP: which of them hung up. */
static int kpoll(unsigned char mask, unsigned long deadline, unsigned char *hup)
{
    unsigned char p[5];
    unsigned r;
    p[0] = mask;
    p[1] = (unsigned char)deadline;
    p[2] = (unsigned char)(deadline >> 8);
    p[3] = (unsigned char)(deadline >> 16);
    p[4] = (unsigned char)(deadline >> 24);
    r = maux_syscall_a(SYS_POLL, p);
    if (r & 0x100u)
        return maux_fail((unsigned char)r);
    /* With a ready result a kernel with patch 0013 returns byte 0 as the mask exclusive-or
     * the hung-up descriptors; an older one leaves it, which reads as none. */
    *hup = (r & 0xFFu) ? p[0] ^ mask : 0;
    return (int)(r & 0xFFu);
}

static unsigned char kind(int fd)
{
    int t = maux_fdstat(fd);
    if (t < 0)
        return T_CLOSED;
    if (t == FDST_PIPE_R)
        return T_PIPE_R;
    if (t == FDST_PIPE_W)
        return T_PIPE_W;
    if (t == FDST_SOCK)
        return T_SOCK;
    if (t >= FD_DEV_BASE && t != FD_DEV_BASE + 4)       /* + 4 is /dev/null */
        return T_READS;
    return T_READY;
}

/* a chip socket's events (A2-982): what was asked, the errors and the hang-up */
static short ksock_events(int fd, short events)
{
    unsigned char parm[6];
    unsigned r;
    short got = 0;
    parm[0] = NETOP_SSTAT;
    parm[1] = (unsigned char)fd;
    parm[2] = parm[3] = parm[4] = parm[5] = 0;
    r = maux_syscall_a(SYS_NET, parm);
    if (r & 0x100u)
        return POLLERR;
    if (r & KSOCK_IN)
        got |= events & POLLIN;
    if (r & KSOCK_OUT)
        got |= events & POLLOUT;
    if (r & KSOCK_HUP)
        got |= POLLHUP;
    if (r & KSOCK_ERR)
        got |= POLLERR;
    return got;
}

/* the gateway's bits for NET_FD(id) as poll's, the asked ones and the errors */
static short sock_events(int fd, short events)
{
    int r = -1;
    short got = 0;
#ifndef __CC65__
    if (MAUX_HAS_SOCKETS)
        r = maux_sock_poll((unsigned char)fd);
#else
    (void)fd;
#endif
    if (r < 0)
        return MAUX_HAS_SOCKETS ? POLLERR : POLLNVAL;
    if (r & NET_POLL_IN)
        got |= events & POLLIN;
    if (r & NET_POLL_OUT)
        got |= events & POLLOUT;
    if (r & NET_POLL_HUP)
        got |= POLLHUP;
    if (r & NET_POLL_ERR)
        got |= POLLERR;
    if (r & NET_POLL_NVAL)
        got |= POLLNVAL;
    return got;
}

int poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    unsigned char type[8];
    unsigned char mask = 0, skip = 0, hup = 0, interval = 2, m, sockets = 0, chip_out = 0;
    unsigned long now, end = 0, until;
    struct pollfd *p;
    nfds_t i;
    int fixed = 0, n, r;

    if (ticks(&now) < 0)
        return -1;
    if (timeout >= 0)
        end = now + ((unsigned long)timeout * 3u + 49u) / 50u;

    for (m = 0; m < 8; ++m)
        type[m] = 0xFF;                         /* not looked at yet */
    for (i = 0; i < nfds; ++i) {
        p = fds + i;
        p->revents = 0;
        if (p->fd < 0)
            continue;
        if (p->fd >= NET_FD_BASE) {
            sockets = 1;
            continue;
        }
        if (p->fd < 8 && type[p->fd] == 0xFF)
            type[p->fd] = kind(p->fd);
        m = p->fd < 8 ? type[p->fd] : T_CLOSED;
        if (m == T_CLOSED)
            p->revents = POLLNVAL;
        else if (m == T_READY)
            p->revents = p->events & (POLLIN | POLLOUT);
        else {
            if (m == T_READS) {
                p->revents = p->events & POLLOUT;
                if (!(p->events & POLLIN))
                    goto counted;
            }
            mask |= bit[p->fd];                 /* pipes always: hang-ups are asked for or not */
            if (m == T_SOCK && (p->events & POLLOUT))
                chip_out |= bit[p->fd];
        }
counted:
        if (p->revents)
            ++fixed;
    }

    for (;;) {
        n = fixed;
        /* writability is not the kernel's to wake on: ask, and ask again after a while */
        if (chip_out)
            for (i = 0; i < nfds; ++i) {
                p = fds + i;
                if ((unsigned)p->fd < 8u && (chip_out & bit[p->fd])) {
                    p->revents = ksock_events(p->fd, p->events);
                    if (p->revents)
                        ++n;
                }
            }
        if (sockets)
            for (i = 0; i < nfds; ++i) {
                p = fds + i;
                if (p->fd >= NET_FD_BASE) {
                    p->revents = sock_events(p->fd, p->events);
                    if (p->revents)
                        ++n;
                }
            }

        /* how long the kernel may sleep: not at all with an answer in hand; a while only when
         * there is something to ask again (the gateway, or a descriptor set aside) */
        if (n || timeout == 0)
            until = now;
        else {
            until = sockets || skip || chip_out ? now + interval : end;
            if (timeout > 0 && (long)(until - end) > 0)
                until = end;
            if (timeout < 0 && !sockets && !skip && !chip_out)
                until = 0;                      /* no deadline */
        }
        if (!until && (n || timeout >= 0 || sockets || skip || chip_out))
            until = 1;
        m = mask & (unsigned char)~skip;
        r = m || !n ? kpoll(m, until, &hup) : 0;
        if (r < 0)
            return -1;
        skip = 0;

        for (i = 0; i < nfds; ++i) {            /* what the kernel's answer means, fd by fd */
            p = fds + i;
            if ((unsigned)p->fd >= 8u || !(r & bit[p->fd]) || (type[p->fd] != T_PIPE_R &&
                type[p->fd] != T_PIPE_W && type[p->fd] != T_READS && type[p->fd] != T_SOCK))
                continue;
            if (type[p->fd] == T_SOCK) {
                p->revents = ksock_events(p->fd, p->events);
                continue;
            }
            if (type[p->fd] == T_PIPE_R) {
                p->revents = p->events & POLLIN;
                if (hup & bit[p->fd])
                    p->revents |= POLLHUP;
            } else if (type[p->fd] == T_PIPE_W) {
                p->revents = hup & bit[p->fd] ? POLLERR : p->events & POLLOUT;
            } else {
                p->revents |= p->events & POLLIN;
            }
        }

        n = 0;
        for (i = 0; i < nfds; ++i)
            if (fds[i].revents)
                ++n;
            else if ((unsigned)fds[i].fd < 8u && (r & bit[fds[i].fd]))
                skip |= bit[fds[i].fd];         /* ready for something nobody asked about */
        if (n || timeout == 0)
            return n;
        if (ticks(&now) < 0)
            return -1;
        if (timeout > 0 && (long)(now - end) >= 0)
            return 0;
        if ((sockets || chip_out) && interval < 16)
            interval <<= 1;
    }
}
