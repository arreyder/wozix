/* Exercise the opt-in and the SDK connection-ID boundary on the HOST card. */
#include <errno.h>
#include <fcntl.h>
#include <net.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    unsigned port, frames;
    int id;

    net_prefer_ksock(1);
    if (argc > 1 && !strcmp(argv[1], "chip")) {
        struct pollfd p;
        char ch;
        id = net_listen(7021, &port);
        if (id < 0 || !NET_IS_CHIP(id) || net_accept(id) != 0 ||
            fcntl(NET_FD(id), F_SETFL, O_NONBLOCK) < 0 ||
            net_accept(id) >= 0 || errno != EAGAIN || net_listen_close(id))
            return 2;
        id = net_listen(7020, &port);
        if (id < 0 || !NET_IS_CHIP(id) || port != 7020)
            return 1;
        p.fd = NET_FD(id);
        p.events = POLLIN;
        if (poll(&p, 1, 3000) != 1)
            return 2;
        {
            int accepted = net_accept(id);
            if (accepted < 0)
                return 3;
            net_set_conn((unsigned)accepted);
        }
        if (!NET_IS_CHIP(net_get_conn()) || net_read(&ch, 1) != 1 || ch != 'A' ||
            net_shutdown_write() >= 0 || errno != ENOSYS ||
            net_write(&ch, 1) != 1 || net_close() || net_listen_close(id))
            return 3;
    } else {
        if (argc == 3 && !strcmp(argv[1], "fallback")) {
            unsigned requested = (unsigned)strtoul(argv[2], NULL, 10);
            frames = net_frames();
            id = net_listen(requested, &port);
            if (id <= 0 || NET_IS_CHIP(id) || port != requested ||
                net_frames() == frames || net_listen_close(id))
                return 4;
        }
        id = net_listen(0, &port);
        if (id <= 0 || NET_IS_CHIP(id) || !port || net_listen_close(id))
            return 5;
    }
    puts("NETRAWT PASS");
    return 0;
}
