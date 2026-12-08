/* net_ping.c -- maux SDK reachability probe (M6 ping).
 *
 * Separate object so non-callers link 0 extra bytes; reuses net.c's
 * xact()/status_error() like every other command (zero new syscalls, zero
 * kernel bytes). The gateway dials (TCP connect) only when AllowPing is set.
 *
 * Wire contract (internal/netgw/gateway.go CmdPing):
 *   'G' payload = ASCII "host:port"; reply [StSuccess, rttLo, rttHi] or [st].
 */
#include <errno.h>
#include <string.h>

#include "internal.h"
#include "../include/net.h"

#define NP_ST_OK 1

int net_ping(const char *hostport, unsigned int *rtt_ms)
{
    const unsigned char *reply;
    unsigned int n;
    int len;

    if (!hostport || !*hostport) {
        errno = EINVAL;
        return -1;
    }
    n = (unsigned int)strlen(hostport);
    if (n == 0 || n > 191) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (maux_xact('G', 0, hostport, (unsigned char)n) < 0)
        return maux_status_error();
    if (maux_lasterr() != NP_ST_OK)
        return maux_status_error();
    len = maux_net_reply(&reply);
    if (len >= 3 && rtt_ms)
        *rtt_ms = (unsigned int)reply[1] | ((unsigned int)reply[2] << 8);
    return 0;
}
