/* poll() for maux programs (A2-961), over SYS_POLL (<maux.h>: maux_poll).
 *
 * Descriptors: 0-7 (pipes, consoles, /dev/ttya0, /dev/null, files) and the gateway
 * connections and listeners of <net.h> as NET_FD(id). timeout is in milliseconds, rounded up
 * to 60 Hz ticks; 0 looks and returns; negative waits.
 *
 * What is reported:
 *   pipe read end   POLLIN: bytes, or no writer left; POLLHUP: no writer left
 *   pipe write end  POLLOUT: PIPE_BUF (128) bytes of room, so a write of up to that will not
 *                   block; POLLERR: no reader left
 *   console         POLLIN: a line (a key when !ICANON) or EOF, on the console on screen;
 *                   POLLOUT always
 *   /dev/ttya0      POLLIN: received bytes; POLLOUT always
 *   files, /dev/null, block devices: POLLIN and POLLOUT as asked
 *   NET_FD(id)      the gateway's POLL: POLLIN (bytes, or a queued connection on a listener),
 *                   POLLOUT, POLLHUP, POLLERR
 *   a closed or unknown descriptor: POLLNVAL
 * The pipe and device conditions are those of the direct-boot kernel with patch 0013; on an
 * older kernel a write end is always ready and no hang-up is reported.
 *
 * The kernel sleeps for descriptors 0-7. The gateway is asked over the serial line, so with a
 * NET_FD in the set poll() asks, sleeps 2 to 16 ticks, and asks again. */
#ifndef MAUX_POLL_H
#define MAUX_POLL_H

#define POLLIN   0x001
#define POLLPRI  0x002
#define POLLOUT  0x004
#define POLLERR  0x008
#define POLLHUP  0x010
#define POLLNVAL 0x020

typedef unsigned nfds_t;

struct pollfd {
    int fd;
    short events;
    short revents;
};

int poll(struct pollfd *fds, nfds_t nfds, int timeout);

#endif
