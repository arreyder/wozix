/* N13 UDP send (sdk/maux/common/net_udp.c). Separate .o so non-callers pay
 * 0 B: the linker pulls it in only when net_send_udp is referenced, and it
 * adds zero kernel bytes (same gateway + frame machinery as everything
 * else). The 1-credit pacing is unchanged: each datagram goes out as one
 * 'U' frame, answered by one status reply, like any other exchange.
 *
 * Payload layout (must match the gateway's CmdSendU): "host:port" NUL
 * datagram-bytes, total bounded by UDP_MAX_PAYLOAD (== gateway MaxPayload).
 * Anything that does not fit, or any malformed hostport, fails closed with
 * errno set and nothing sent.
 */
#include <string.h>
#include <errno.h>

#include "internal.h"
#include "../include/net.h"

/* Mirrors net.c's MAX_PAYLOAD and the gateway's MaxPayload; all three must
 * agree because a guest frame cannot carry more than one MaxPayload body. */
#define UDP_MAX_PAYLOAD 192
/* FujiNet status for success (net.c ST_OK). */
#define UDP_ST_OK 1

int net_send_udp(const char *hostport, const void *data, unsigned int len)
{
    /* BSS, not stack: the 6502 C stack is small and the buffer is up to
     * a full frame. (One live call at a time: the line lock inside xact
     * serializes exchanges anyway.) */
    static unsigned char p[UDP_MAX_PAYLOAD];
    unsigned hn, n;

    if (!hostport || !*hostport) {
        errno = EINVAL;
        return -1;
    }
    if (data == 0 && len != 0) {
        errno = EINVAL;
        return -1;
    }
    hn = (unsigned)strlen(hostport);
    if (hn == 0 || hn > UDP_MAX_PAYLOAD - 2) {
        errno = ENAMETOOLONG;   /* same convention as net_open's spec cap */
        return -1;
    }
    if (len > UDP_MAX_PAYLOAD - hn - 1) {
        errno = EINVAL;         /* must fit one frame; no fragmentation */
        return -1;
    }
    memcpy(p, hostport, hn);
    p[hn] = '\0';
    if (len)
        memcpy(p + hn + 1, data, len);
    n = hn + 1 + len;
    if (xact('U', 0, p, (unsigned char)n) < 0)
        return status_error();
    if (lasterr != UDP_ST_OK)
        return status_error();
    return 0;
}
