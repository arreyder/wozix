/* <ksock.h> (A2-982): SYS_NET operations 7 and 8 of the direct-boot kernel. */
#include <errno.h>
#include <string.h>
#include "../include/ksock.h"
#include "internal.h"

int ksock_open(int type, const unsigned char *addr, unsigned port, unsigned lport)
{
    static unsigned char block[8];      /* local port, peer address, peer port */
    unsigned char parm[6];
    unsigned r;
    block[0] = (unsigned char)(lport >> 8);
    block[1] = (unsigned char)lport;
    memcpy(block + 2, addr, 4);
    block[6] = (unsigned char)(port >> 8);
    block[7] = (unsigned char)port;
    parm[0] = NETOP_SOCK;
    parm[1] = (unsigned char)type;
    parm[2] = (unsigned char)(unsigned)block;
    parm[3] = (unsigned char)((unsigned)block >> 8);
    parm[4] = parm[5] = 0;
    r = maux_syscall_a(SYS_NET, parm);
    if (r & 0x100u)
        return maux_fail((unsigned char)r);
    return (int)(r & 0xFFu);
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
