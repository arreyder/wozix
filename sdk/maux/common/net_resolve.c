/* hostname resolution (sdk/maux/common/net_resolve.c) -- A2-652.
 *
 * Separate .o, exactly like net_udp.c/net_ping.c: the linker pulls it in only
 * when net_resolve is referenced, so non-callers pay 0 B and it adds zero
 * kernel bytes (it reuses net.c's existing frame machinery, no new syscalls).
 *
 * Wire contract (internal/netgw/gateway.go CmdResolve = 'N'):
 *   payload = the hostname (1..191 bytes, no NUL);
 *   reply   = [StSuccess, addr0, NUL, addr1, NUL, ...] bounded by MaxPayload,
 *             or a single failure status byte (StInvalidCommand /
 *             StServerGeneral) with no addresses.
 * maux_net_reply() (net.c) already strips StSuccess, so `reply` below starts
 * at the first address character (index 0, not 1 -- A2-678); this object only
 * copies the NUL-separated list out and counts the entries.
 */
#include <errno.h>
#include <string.h>

#include "internal.h"
#include "../include/net.h"

/* Mirrors net_ping.c's cap: one guest frame body holds at most MaxPayload. */
#define NR_MAX_NAME 191
/* FujiNet status for success (net.c ST_OK). */
#define NR_ST_OK 1

int net_resolve(const char *name, char *out, unsigned int cap)
{
    const unsigned char *reply;
    unsigned int n, i, end, used = 0;
    int rlen, count = 0;

    if (!name || !*name) {
        errno = EINVAL;
        return -1;
    }
    if (!out || cap < 2) {
        errno = EINVAL;
        return -1;
    }
    n = (unsigned int)strlen(name);
    if (n > NR_MAX_NAME) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (maux_xact('N', 0, name, (unsigned char)n) < 0)
        return maux_status_error();
    if (maux_lasterr() != NR_ST_OK)
        return maux_status_error();
    rlen = maux_net_reply(&reply);
    if (rlen < 1) {          /* empty payload: no address came back */
        errno = EIO;
        return -1;
    }
    end = (unsigned int)rlen;
    i = 0;                   /* maux_net_reply already stripped the status byte */
    while (i < end) {
        unsigned int s = i;
        while (i < end && reply[i] != 0)
            i++;
        if (i > s) {
            unsigned int tlen = i - s;
            if (used + tlen + 1u > cap)
                break;        /* out is full: keep what fits, stop cleanly */
            memcpy(out + used, reply + s, tlen);
            out[used + tlen] = '\0';
            used += tlen + 1u;
            count++;
        }
        if (i < end)
            i++;             /* skip the NUL separator */
    }
    if (count == 0) {
        errno = EIO;
        return -1;
    }
    return count;
}
