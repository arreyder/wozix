/* Optional raw TCP transport for callers that can use full close. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "internal.h"
#include "../include/ksock.h"
#include "../include/net.h"
#include "../include/kstat.h"

static unsigned char unavailable, probe_bank, refuse_gateway;

/* MAUX_CHIP_FALLBACK hands the open to the serial gateway. A caller that has
 * refused the gateway gets -1/ENODEV instead, so nothing reaches the SSC line
 * (A2-1253). The chip's own errno is not propagated: ENOSYS on a CoGS and
 * ENODEV on a machine with no chip both mean "no chip path here", and the
 * caller's next move -- net_open fails -- is the same one. */
static int fall_back(void)
{
    if (refuse_gateway) {
        errno = ENODEV;
        return -1;
    }
    return MAUX_CHIP_FALLBACK;
}

/* Only complete tcp://IPv4:port endpoints are eligible. */
static int raw_endpoint(const char *spec, unsigned char ip[4], unsigned *port)
{
    unsigned long value;
    unsigned i;

    if ((spec[0] | 32) != 't' || (spec[1] | 32) != 'c' ||
        (spec[2] | 32) != 'p' || strncmp(spec + 3, "://", 3))
        return 0;
    spec += 6;
    for (i = 0; i < 4; ++i) {
        if (*spec < '0' || *spec > '9')
            return 0;
        value = 0;
        do {
            value = value * 10 + (*spec++ - '0');
            if (value > 255)
                return 0;
        } while (*spec >= '0' && *spec <= '9');
        ip[i] = (unsigned char)value;
        if (*spec++ != (i == 3 ? ':' : '.'))
            return 0;
    }
    if (ip[0] == 127 || *spec < '0' || *spec > '9')
        return 0;
    value = 0;
    do {
        value = value * 10 + (*spec++ - '0');
        if (value > 65535UL)
            return 0;
    } while (*spec >= '0' && *spec <= '9');
    *port = (unsigned)value;
    return *spec == '\0' && value != 0;
}

static int connect_ready(int fd, unsigned timeout)
{
    struct maux_tickinfo tick;
    unsigned long end;
    int st;
    if (maux_tick(&tick) < 0)
        return -1;
    end = tick.ticks + timeout;
    for (;;) {
        st = ksock_status(fd);
        if (st < 0)
            return -1;
        if (st & KSOCK_ERR) {
            errno = st & KSOCK_TIMEO ? ETIMEDOUT : ECONNREFUSED;
            return -1;
        }
        if (st & KSOCK_CONN)
            return 0;
        if (maux_tick(&tick) < 0)
            return -1;
        if ((long)(tick.ticks - end) >= 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        if (maux_poll(0, tick.ticks + 2) < 0)
            return -1;
    }
}

static int open_chip(const char *spec, unsigned port, unsigned timeout)
{
    unsigned char ip[4];
    int fd;
    if (probe_bank != BANK_ID) {
        probe_bank = BANK_ID;
        unavailable = 0;
    }
    if (unavailable || (spec ? !raw_endpoint(spec, ip, &port) : !port))
        return fall_back();
    fd = spec ? ksock_open(KSOCK_TCP, ip, port, 0) : ksock_listen(port);
    if (fd < 0) {
        /* The pre-socket SYS_NET dispatcher returns EINVAL for the
         * unknown operation. The endpoint and fixed port are validated above. */
        if (errno == ENODEV || errno == ENOSYS || errno == EINVAL) {
            unavailable = 1;
            return fall_back();
        }
        return -1;
    }
    if (spec && connect_ready(fd, timeout) < 0) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

int (*maux_chip_listen)(unsigned port, unsigned reserve);

static int open_chip_listen(unsigned port, unsigned reserve)
{
    int fd;
    if (reserve > 3u) {
        errno = EINVAL;
        return -1;
    }
    if (probe_bank != BANK_ID) {
        probe_bank = BANK_ID;
        unavailable = 0;
    }
    if (unavailable || !port)
        return fall_back();
    fd = ksock_listen_quota(port, reserve);
    if (fd < 0) {
        if (errno == ENODEV || errno == ENOSYS || errno == EINVAL) {
            unavailable = 1;
            return fall_back();
        }
        return -1;
    }
    return fd;
}

void net_prefer_ksock(int enabled)
{
    const char *backend = enabled ? getenv("MAUX_NET_BACKEND") : 0;
    int on = enabled && (!backend || strcmp(backend, "netd"));
    maux_chip_open = on ? open_chip : 0;
    maux_chip_listen = on ? open_chip_listen : 0;
}

void net_refuse_gateway(int refuse)
{
    refuse_gateway = (unsigned char)(refuse != 0);
}
