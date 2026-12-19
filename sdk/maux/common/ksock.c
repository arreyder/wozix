/* <ksock.h> (A2-982): SYS_NET operations 7 and 8 of the direct-boot kernel. */
#include <errno.h>
#include <string.h>
#include "../include/ksock.h"
#include "internal.h"

static unsigned char block[8];          /* local port, peer address, peer port */

/* NETOP_SOCK and NETOP_LISTEN: the block's address in the call's buffer */
static int open_op(unsigned char op, unsigned char type)
{
    unsigned char parm[6];
    unsigned r;
    parm[0] = op;
    parm[1] = type;
    parm[2] = (unsigned char)(unsigned)block;
    parm[3] = (unsigned char)((unsigned)block >> 8);
    parm[4] = parm[5] = 0;
    r = maux_syscall_a(SYS_NET, parm);
    if (r & 0x100u)
        return maux_fail((unsigned char)r);
    return (int)(r & 0xFFu);
}

static void local_port(unsigned lport)
{
    block[0] = (unsigned char)(lport >> 8);
    block[1] = (unsigned char)lport;
}

int ksock_open(int type, const unsigned char *addr, unsigned port, unsigned lport)
{
    local_port(lport);
    memcpy(block + 2, addr, 4);
    block[6] = (unsigned char)(port >> 8);
    block[7] = (unsigned char)port;
    return open_op(NETOP_SOCK, (unsigned char)type);
}

int ksock_listen(unsigned port)
{
    local_port(port);
    return open_op(NETOP_LISTEN, KSOCK_TCP);
}

int maux_ksock_try_accept(int fd)
{
    unsigned char parm[6] = {NETOP_ACCEPT, 0, 0, 0, 0, 0};
    unsigned r;
    parm[1] = (unsigned char)fd;
    r = maux_syscall_a(SYS_NET, parm);
    return r & 0x100u ? maux_fail((unsigned char)r) : (int)(r & 0xFFu);
}

int ksock_accept(int fd)
{
    for (;;) {
        int result = maux_ksock_try_accept(fd);
        if (result >= 0 || errno != EAGAIN || maux_nb_get(fd))
            return result;
        if (maux_poll((unsigned char)(1u << fd), 0) < 0)
            return -1;
    }
}

int ksock_status(int fd)
{
    unsigned char parm[6];
    unsigned r;
    parm[0] = NETOP_SSTAT;
    parm[1] = (unsigned char)fd;
    parm[2] = parm[3] = parm[4] = parm[5] = 0;
    r = maux_syscall_a(SYS_NET, parm);
    if (r & 0x100u)
        return maux_fail((unsigned char)r);
    return (int)(r & 0xFFu);
}
