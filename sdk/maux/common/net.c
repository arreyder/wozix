/* Protocol v3 over the kernel's interrupt-driven SSC receive ring. */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "internal.h"
#include "net_window.h"
#include "../include/net.h"
#include "../include/ksock.h"

#define SYS_NET 28
#define NET_INIT 0
#define NET_AVAIL 1
#define NET_LOCK 2
#define NET_UNLOCK 3
#define NET_FLUSH 4
#define NET_STATS 5
#define NET_UNWAIT 6

#define FRAME_FLAG 0x7E
#define FRAME_ESC 0x7D
#define FRAME_CREDIT 0x16
#define FRAME_HEADER 10
#define FRAME_OVERHEAD (FRAME_HEADER + 2)
#define MAX_PAYLOAD 192
#define MAX_READ 128
#define CONTENDED_READ 48
#define SLOW_HANDOFF 240u         /* four seconds at nominal tick cadence */
#define MAX_REPLY_WINDOW 8
#define FRAME_TIMEOUT 1800u      /* paced frame under scheduler contention */
#define FRAME_GAP 180u           /* no reply progress for three seconds */
#define FRAME_ATTEMPTS 2
#define LOCK_TIMEOUT 3600u       /* wait for a per-frame lock handoff */
#define LOCK_EXPIRE_TICKS 16u    /* kernel NET_EXPIRE handoff window */
#define STREAM_TIMEOUT 1800u     /* maximum wait for remote progress */
#define ST_OK 1
#define ST_EOF 136
#define ST_TIMEOUT 138
#define ST_RESET 204
#define ST_NOT_CONNECTED 207

static volatile unsigned char *acia;
static int rxfd = -1;
static unsigned char pid;
/* A2-1029: hot connection id (a2zp-advisor via httpd: 44 refs,
 * address never taken); clang-only so host tests are unchanged. */
#if defined(__clang__)
#define NET_ZP __attribute__((section(".zp.bss")))
#else
#define NET_ZP
#endif
static NET_ZP unsigned conn;
/* Set only by the separately linked opt-in module. */
int (*maux_chip_open)(const char *spec, unsigned port, unsigned timeout);
NET_ZP unsigned char lasterr;   /* shared with net_udp.c (see internal.h); A2-1029: 25 refs in httpd */
static unsigned seq;
static unsigned char epoch[4];   /* little-endian, all zero before HELLO */
static unsigned char synced;
/* P14: strict one-byte pacing. A2-479 proved that any window > 1 lets the host
 * emit contiguous reply bytes with no inter-byte gap, and the 6551's shift
 * register is wire-clocked -- a kernel SEI stretch (measured to 9.6 ms in
 * ProDOS) loses a byte mid-burst. window = 1 keeps at most one byte in flight
 * for 0 overruns. Explicit windows up to 8 are experimental and require
 * a matching gateway credit limit and verified receive flow control. */
/* A2-2801: back to 1. A2-1047's pipelined default of 8 brought the SSC
 * overruns above back (maux-tcp: 2-4 per run with two anc streams + bsort).
 * Pipelining stays opt-in: NET_REPLY_WINDOW or net_set_reply_window(). */
static unsigned char reply_window = 1;
static unsigned char read_limit = MAX_READ;
static unsigned stream_timeout = STREAM_TIMEOUT;
static unsigned char tx[FRAME_OVERHEAD + MAX_PAYLOAD];
static unsigned char rx[FRAME_OVERHEAD + MAX_PAYLOAD];
static unsigned char rlen;
static unsigned long nframes;

static int serial_call(unsigned char op, unsigned char arg)
{
    unsigned char parm[6] = {0};
    unsigned r;
    parm[0] = op;
    parm[1] = arg;
    r = maux_syscall_a(SYS_NET, parm);
    return r & 0x100 ? maux_fail((unsigned char)r) : (int)r;
}

static int now_ticks(unsigned long *out)
{
    static unsigned char tb[5];
    void *parm[1];
    unsigned char e;
    parm[0] = tb;
    if ((e = maux_syscall(SYS_TICK, parm)) != 0)
        return maux_fail(e);
    if (tb[0] == 0 || tb[0] == 3) {
        errno = ENOSYS;
        return -1;
    }
    *out = (unsigned long)tb[1] | ((unsigned long)tb[2] << 8)
           | ((unsigned long)tb[3] << 16) | ((unsigned long)tb[4] << 24);
    return 0;
}

static int timeout(void)
{
    lasterr = ST_TIMEOUT;
    errno = ETIMEDOUT;
    return -1;
}

static int sleep_tick1(unsigned long now)
{
    unsigned long dl = now + 1UL;
    unsigned char e = maux_syscall(SYS_SLPUNTIL, &dl);
    return e ? maux_fail(e) : 0;
}

static int pause_until(unsigned start, unsigned ticks)
{
    unsigned long now;
    if (now_ticks(&now) < 0)
        return -1;
    if ((unsigned)((unsigned)now - start) >= ticks)
        return timeout();
    return sleep_tick1(now);
}

static int lock_timed(unsigned long deadline)
{
    unsigned char parm[6];
    unsigned r;
    parm[0] = NET_LOCK;
    parm[1] = 1;
    parm[2] = (unsigned char)deadline;
    parm[3] = (unsigned char)(deadline >> 8);
    parm[4] = (unsigned char)(deadline >> 16);
    parm[5] = (unsigned char)(deadline >> 24);
    r = maux_syscall_a(SYS_NET, parm);
    return r & 0x100 ? maux_fail((unsigned char)r) : (int)r;
}

static int lock_line(void)
{
    int saved, contended = 0;
    unsigned long start, now, rem, step;
    if (now_ticks(&start) < 0)
        return -1;
    if (serial_call(NET_LOCK, 0) != 0) {
        if (OSERROR != MAUX_ERR_AGAIN)
            return -1;
        contended = 1;
        for (;;) {
            if (now_ticks(&now) < 0)
                goto abort_wait;
            if (now - start >= (unsigned long)LOCK_TIMEOUT) {
                timeout();
                goto abort_wait;
            }
            rem = (unsigned long)LOCK_TIMEOUT - (now - start);
            step = rem < (unsigned long)LOCK_EXPIRE_TICKS ? rem : (unsigned long)LOCK_EXPIRE_TICKS;
            if (lock_timed(now + step) == 0)
                break;
            if (OSERROR != MAUX_ERR_AGAIN)
                goto abort_wait;
        }
    }
    /* Long paced replies otherwise hold the SSC while all the other
     * clients wait. Keep normal frames for idle and lightly loaded lines. */
    if (contended && read_limit > CONTENDED_READ
        && now_ticks(&now) == 0 && now - start >= (unsigned long)SLOW_HANDOFF)
        read_limit = CONTENDED_READ;
    return 0;
abort_wait:
    saved = errno;
    serial_call(NET_UNWAIT, 0);
    errno = saved;
    return -1;
}

/* A2-698: 9600 8N1 by default (the emulated SSC's DIP switches pin the wire
 * to it); NET_BAUD=19200 selects 0x1F. */
static int net_baud_8n1(void)
{
    const char *e = getenv("NET_BAUD");
    if (e && strcmp(e, "19200") == 0)
        return 0x1F;
    return 0x1E;
}

static int init_line(void)
{
    int slot;
    if (acia)
        return 0;
    slot = serial_call(NET_INIT, net_baud_8n1()); /* 9600 8N1 default */
    if (slot < 0)
        return -1;
    rxfd = open("/dev/ttya0", O_RDONLY);
    if (rxfd < 0)
        return -1;
    acia = (volatile unsigned char *)(0xC088 + slot * 16);
    return 0;
}

#if defined(__mos__) && defined(__clang__)
/* leaf: the asm form never calls back, so LLVM-MOS may keep its callers'
 * frames on the static stack. */
__attribute__((leaf)) unsigned maux__crc16(const unsigned char *p,
                                          unsigned char n); /* llvm-mos/crc16.s */
#define crc16 maux__crc16
#else
static unsigned crc16(const unsigned char *p, unsigned char n)
{
    unsigned crc = 0xFFFF;
    while (n--) {
        unsigned char x = (unsigned char)(crc >> 8) ^ *p++;
        /* Fold the eight CCITT steps into one byte update (poly $1021). */
        x ^= x >> 4;
        crc = (crc << 8) ^ ((unsigned)x << 12) ^ ((unsigned)x << 5) ^ x;
    }
    return crc;
}
#endif

static int putb(unsigned char b)
{
    unsigned char polls = 128;
    unsigned start;
    /* Wait up to a character time in user mode. A stuck transmitter
     * yields and remains interruptible instead of spinning. */
    while (!(acia[1] & 0x10)) {
        if (!--polls) {
            start = (unsigned)clock();
            do {
                if (pause_until(start, FRAME_GAP) < 0)
                    return -1;
            } while (!(acia[1] & 0x10));
            break;
        }
    }
    acia[0] = b;
    return 0;
}

static int yield_intr(void)
{
    unsigned long now;
    return now_ticks(&now) < 0 ? -1 : sleep_tick1(now);
}

static int send_frame(unsigned char len)
{
    unsigned char i, b;
    if (putb(FRAME_FLAG) < 0)
        return -1;
    for (i = 0; i < len; ++i) {
        /* Give caught signals a delivery point during a long send. */
        if (maux_intr_hook && !(i & 31) && yield_intr() < 0)
            return -1;
        b = tx[i];
        if (b == FRAME_FLAG || b == FRAME_ESC || b == 0x11 || b == 0x13 || b == FRAME_CREDIT) {
            if (putb(FRAME_ESC) < 0)
                return -1;
            b ^= 0x20;
        }
        if (putb(b) < 0)
            return -1;
    }
    return putb(FRAME_FLAG);
}

static int send_credits(unsigned char count)
{
    while (count--)
        if (putb(FRAME_CREDIT) < 0)
            return -1;
    return 0;
}

static int receive_frame(unsigned char cmd, unsigned char id, unsigned char window)
{
    unsigned char in = 0, esc = 0, count = 0, b, i;
    unsigned char outstanding = window;
    unsigned long start, now, dl, end_dl;
    unsigned crc;
    int avail, n;
    static unsigned char chunk[MAX_REPLY_WINDOW]; /* bounded interrupt-masked read */
    if (now_ticks(&start) < 0)
        return -1;
    end_dl = start + (unsigned long)FRAME_TIMEOUT;
    if (send_credits(window) < 0)
        return -1;
    for (;;) {
        avail = serial_call(NET_AVAIL, 0);
        if (avail < 0)
            return -1;
        if (!avail) {
            /* Slow path: read the clock only when we must wait for a byte, and
             * measure FRAME_GAP from the wait start (the previous byte was just
             * consumed). */
            if (now_ticks(&now) < 0)
                return -1;
            if (now - start >= (unsigned long)FRAME_TIMEOUT)
                return timeout();
            dl = now + (unsigned long)FRAME_GAP;
            if (dl > end_dl)
                dl = end_dl;
            if (!dl)
                dl = 1UL;
            avail = maux_poll(MAUX_POLL_FD(rxfd), dl);
            if (avail < 0)
                return -1;
            if (!avail)
                return timeout();
        }
        n = read(rxfd, chunk, sizeof chunk);
        if (n < 0)
            return -1;
        /* Window pacing: grant the next credit before decoding, so the host can
         * transmit the next byte while the guest decodes this one (still at most
         * window bytes in flight). A trailing credit from an odd-length frame is
         * dropped by the gateway on the next request. */
        if (n >= outstanding) {
            if (send_credits(window) < 0)
                return -1;
            outstanding = window;
        } else {
            outstanding -= n;
        }
        for (i = 0; i < n; ++i) {
            b = chunk[i];
            if (b == 0x11 || b == 0x13)
                continue;
            if (b == FRAME_FLAG) {
                if (in && !esc && count > FRAME_OVERHEAD && rx[0] == 0x31 && rx[1] == pid
                    && rx[2] == (unsigned char)seq && rx[3] == seq >> 8
                    && rx[4] == (cmd | 0x80) && rx[5] == id) {
                    crc = crc16(rx, count - 2);
                    if (crc == ((unsigned)rx[count - 2] << 8 | rx[count - 1])
                        && (cmd == 'H' || !memcmp(rx + 6, epoch, sizeof epoch)
                            || (count == FRAME_OVERHEAD + 1 && rx[FRAME_HEADER] == ST_RESET))) {
                        rlen = count - FRAME_OVERHEAD;
                        lasterr = rx[FRAME_HEADER];
                        return 0;
                    }
                }
                count = esc = 0;
                in = 1;
            } else if (in) {
                if (count == sizeof rx)
                    in = 0;
                else if (esc) {
                    rx[count++] = b ^ 0x20;
                    esc = 0;
                } else if (b == FRAME_ESC)
                    esc = 1;
                else
                    rx[count++] = b;
            }
        }
    }
}

static int exchange(unsigned char cmd, unsigned char id, const void *p, unsigned char n)
{
    unsigned crc;
    unsigned char attempt, end = FRAME_HEADER + n;
    tx[0] = 0x31;               /* version 3, network service 1 */
    tx[1] = pid;
    ++seq;
    tx[2] = (unsigned char)seq;
    tx[3] = seq >> 8;
    tx[4] = cmd;
    tx[5] = id;
    memcpy(tx + 6, epoch, sizeof epoch);
    if (n)
        memcpy(tx + FRAME_HEADER, p, n);
    crc = crc16(tx, end);
    tx[end] = crc >> 8;
    tx[end + 1] = (unsigned char)crc;
    for (attempt = 0; attempt < (cmd == 'C' ? 1 : FRAME_ATTEMPTS); ++attempt) {
        lasterr = 0;
        if (serial_call(NET_FLUSH, 0) < 0)
            return -1;
        ++nframes;
        if (send_frame(end + 2) < 0)
            return -1;
        if (receive_frame(cmd, id, cmd == 'C' ? 1 : reply_window) == 0) {
            if (cmd == 'H' && lasterr == ST_OK && rlen == 7 && rx[FRAME_HEADER + 1] == 3) {
                memcpy(epoch, rx + 6, sizeof epoch);
                synced = 1;
            } else if (lasterr == ST_RESET && rlen == 1) {
                synced = 0;
                if (!NET_IS_CHIP(conn))
                    conn = 0;
            }
            return 0;
        }
        if (lasterr != ST_TIMEOUT)
            return -1;
        if (cmd != 'C')
            reply_window = 1;
    }
    return -1;
}

/* Shared with net_udp.c (see internal.h); maps the last FujiNet status. */
int status_error(void)
{
    switch (lasterr) {
    case ST_TIMEOUT: case 202: errno = ETIMEDOUT; break;
    case ST_RESET: errno = ECONNRESET; break;
    case ST_NOT_CONNECTED: errno = ENOTCONN; break;
    case 200: errno = ECONNREFUSED; break;
    case 201: errno = EHOSTUNREACH; break;
    case 170: errno = ENOENT; break;
    case 167: errno = EACCES; break;
    case 165: errno = EINVAL; break;
    case 255: errno = ENOMEM; break;
    default: errno = EIO; break;
    }
    return -1;
}

/* Shared with net_udp.c (see internal.h). */
int xact(unsigned char cmd, unsigned char id, const void *p, unsigned char n)
{
    int r = -1, saved;
    unsigned char current = BANK_ID;
    lasterr = 0;
    if (current != pid) {
        pid = current;
        synced = 0;
        if (!NET_IS_CHIP(conn))
            conn = 0;
    }
    if (lock_line() < 0)
        return -1;
    if (init_line() == 0 && (synced || (exchange('H', 0, 0, 0) == 0 && synced)))
        r = exchange(cmd, id, p, n);
    else if (lasterr && lasterr != ST_TIMEOUT)
        status_error();
    saved = errno;
    serial_call(NET_UNLOCK, 0);
    errno = saved;
    return r;
}

/* net_listen.c bridge. These are NEW functions, each in its own section
 * (-ffunction-sections), so --gc-sections drops them for non-callers: anc.map
 * carries 0 linked listener symbols. net.c's internals stay static so xact/
 * status_error remain inlinable, but note LLVM-MOS's app-link LTO may still
 * re-layout net.c (anc.bin can differ by a few bytes even with 0 linked
 * bridge code). */
/* net_ping.c bridge. NEW functions, each in its own -ffunction-sections
 * section, so --gc-sections drops them for non-callers (anc.map carries 0
 * net_ping/maux_xact symbols); net.c's internals stay static. */
int maux_xact(unsigned char cmd, unsigned char id, const void *p, unsigned char n)
{
    return xact(cmd, id, p, n);
}

int maux_status_error(void)
{
    return status_error();
}

int maux_lasterr(void)
{
    return (int)lasterr;
}

int maux_net_reply(const unsigned char **out)
{
    if (rlen < 1)
        return -1;
    *out = rx + FRAME_HEADER + 1;
    return (int)(rlen - 1);
}

/* net_listen.c: select the active conn (an accepted connID or a listener id)
 * so net_read/net_write/net_poll/net_close operate on it. */
void maux_set_conn(unsigned id)
{
    conn = id;
}

unsigned maux_get_conn(void)
{
    return conn;
}

/* net_poll() of ID, leaving the active connection as it was (poll(), A2-961) */
int maux_sock_poll(unsigned char id)
{
    unsigned prev = conn;
    int r;
    conn = id;
    r = net_poll();
    conn = prev;
    return r;
}

void net_set_timeout(unsigned ticks)
{
    stream_timeout = ticks ? ticks : STREAM_TIMEOUT;
}

int net_set_reply_window(unsigned char credits)
{
    if (!credits || credits > MAX_REPLY_WINDOW) {
        errno = EINVAL;
        return -1;
    }
    reply_window = credits;
    return 0;
}

int net_cancel(void)
{
    int r = net_close();
    synced = 0;  /* next HELLO also reaps an unacknowledged OPEN or CLOSE */
    return r;
}

static int operation_failed(void)
{
    int saved = errno;
    unsigned char status = lasterr;
    if (saved == EINTR || saved == ETIMEDOUT) {
        net_cancel();
        if (saved == EINTR && maux_intr_hook)
            maux_intr_hook();
        lasterr = status;
        errno = saved;
    }
    return -1;
}

unsigned char net_error(void)
{
    return NET_IS_CHIP(conn) ? 0 : lasterr;
}

unsigned long net_frames(void)
{
    return nframes;
}

int net_serial_stats(unsigned *irqs, unsigned *overruns, unsigned *drops)
{
    unsigned char buf[7], parm[6] = {0};
    unsigned addr = (unsigned)buf;
    unsigned r;
    parm[0] = NET_STATS;
    parm[2] = (unsigned char)addr;
    parm[3] = addr >> 8;
    r = maux_syscall_a(SYS_NET, parm);
    if (r & 0x100)
        return maux_fail((unsigned char)r);
    *irqs = buf[0] | (unsigned)buf[1] << 8;
    *overruns = buf[2] | (unsigned)buf[3] << 8;
    *drops = buf[4] | (unsigned)buf[5] << 8;
    return 0;
}

static int invalid_reply(void)
{
    errno = EIO;
    return -1;
}

static int require_connection(void)
{
    if (conn && pid == BANK_ID)
        return 0;
    lasterr = ST_NOT_CONNECTED;
    return status_error();
}

int net_status(struct net_status *st)
{
    if (NET_IS_CHIP(conn)) {
        int flags = ksock_status(NET_FD(conn));
        if (flags < 0)
            return -1;
        st->avail = (flags & KSOCK_IN) != 0;
        st->connected = (flags & (KSOCK_CONN | KSOCK_IN)) != 0;
        st->error = flags & KSOCK_ERR ? ST_RESET : ST_OK;
        return 0;
    }
    if (require_connection() < 0)
        return -1;
    if (xact('S', conn, 0, 0) < 0)
        return operation_failed();
    if (lasterr != ST_OK)
        return status_error();
    if (rlen != 7)
        return invalid_reply();
    st->avail = rx[FRAME_HEADER + 1] | (unsigned)rx[FRAME_HEADER + 2] << 8;
    st->connected = rx[FRAME_HEADER + 3] == 1;
    st->error = rx[FRAME_HEADER + 4];
    return 0;
}

/* A2-1399/A2-1410: the kernel fd of the current connection for
 * maux_poll().  A chip handle answers NET_FD(conn); the stream
 * transport (SLIP/netgw over the SSC) is not a chip handle and its
 * pollable fd is the line's receive fd (net.c:308 already polls it). */
int net_poll_fd(void)
{
    if (conn && NET_IS_CHIP(conn))
        return NET_FD(conn);
    if (rxfd >= 0)
        return rxfd;
    return -1;
}

int net_open(const char *spec)
{
    static unsigned char p[MAX_PAYLOAD];
    struct net_status st;
    unsigned n, start;
    int saved;
    unsigned char error;
    if ((spec[0] == 'N' || spec[0] == 'n') && spec[1] == ':')
        spec += 2;
    n = strlen(spec);
    if (n > MAX_PAYLOAD - 1) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (conn && (NET_IS_CHIP(conn) || pid == BANK_ID) && net_close() < 0)
        return -1;
    if (maux_chip_open) {
        int fd = maux_chip_open(spec, 0, stream_timeout);
        if (fd != MAUX_CHIP_FALLBACK) {
            lasterr = 0;
            if (fd < 0)
                return -1;
            conn = NET_FD(fd);
            return 0;
        }
    }
    read_limit = MAX_READ;
    {
        const char *setting = getenv("NET_REPLY_WINDOW");
        if (setting) {
            int w = net_window_parse(setting);
            if (!w) { errno = EINVAL; return -1; }
            reply_window = (unsigned char)w;
        }
    }
    p[0] = 4;                   /* read (HTTP GET) */
    memcpy(p + 1, spec, n);
    if (xact('O', 0, p, (unsigned char)(n + 1)) < 0)
        return operation_failed();
    if (lasterr != ST_OK)
        return status_error();
    if (rlen != 2 || !rx[FRAME_HEADER + 1])
        return invalid_reply();
    conn = rx[FRAME_HEADER + 1];
    start = (unsigned)clock();
    do {
        if (net_status(&st) < 0)
            break;
        if (rx[FRAME_HEADER + 3] != 0) /* beyond the connecting state */
            return 0;
    } while (pause_until(start, stream_timeout) == 0);
    saved = errno;
    error = lasterr;
    if (conn)
        net_close();
    lasterr = error;
    errno = saved;
    return operation_failed();
}

/* A2-961: O_NONBLOCK, a bit for each connection or listener id (fcntl(NET_FD(id), ...)).
 * poll() reaches these two by weak reference, so a program that uses neither poll() nor
 * fcntl() links neither. */
static unsigned char nbset[32];

int maux_sock_nonblock(unsigned char id, int set)
{
    unsigned char b = (unsigned char)(1u << (id & 7)), i = id >> 3;
    if (set > 0)
        nbset[i] |= b;
    else if (!set)
        nbset[i] &= (unsigned char)~b;
    return (nbset[i] & b) != 0;
}

/* A2-3525: the gateway has no fd for fcntl(); event mode sets its
 * nonblocking read/write bit through the same nbset. */
void net_nonblock(unsigned int id, int set)
{
    maux_sock_nonblock((unsigned char)(id & 0xFFu), set);
}

/* would have to wait, and the caller asked not to */
static int would_block(void)
{
    errno = EAGAIN;
    return -1;
}

int net_read(void *buf, unsigned n)
{
    unsigned char want;
    unsigned start;
    if (!n)
        return 0;
    if (NET_IS_CHIP(conn)) {
        int fd = NET_FD(conn);
        if (!maux_nb_get(fd)) {
            unsigned long now;
            int ready;
            if (now_ticks(&now) < 0)
                return -1;
            ready = maux_poll((unsigned char)(1u << fd), now + stream_timeout);
            if (ready <= 0)
                return ready < 0 ? -1 : timeout();
        }
        return read(fd, buf, n);
    }
    if (require_connection() < 0)
        return -1;
    want = n > read_limit ? read_limit : (unsigned char)n;
    start = (unsigned)clock();
    do {
        if (xact('R', conn, &want, 1) < 0)
            return operation_failed();
        if (lasterr == ST_EOF)
            return 0;
        if (lasterr != ST_OK)
            return status_error();
        if (rlen < 2 || rlen > want + 2u)
            return invalid_reply();
        if (rlen > 2) {
            memcpy(buf, rx + FRAME_HEADER + 2, rlen - 2u);
            return rlen - 2;
        }
        if (maux_sock_nonblock(conn, -1))
            return would_block();
    } while (pause_until(start, stream_timeout) == 0);
    return operation_failed();
}

int net_write(const void *buf, unsigned n)
{
    unsigned char count = n > MAX_PAYLOAD ? MAX_PAYLOAD : (unsigned char)n;
    if (!n)
        return 0;
    if (NET_IS_CHIP(conn))
        return write(NET_FD(conn), buf, n);
    if (require_connection() < 0)
        return -1;
    if (xact('W', conn, buf, count) < 0)
        return operation_failed();
    if (lasterr != ST_OK)
        return status_error();
    if (rlen != 2 || rx[FRAME_HEADER + 1] > count)
        return invalid_reply();
    if (!rx[FRAME_HEADER + 1] && maux_sock_nonblock(conn, -1))
        return would_block();
    return rx[FRAME_HEADER + 1];
}

int net_poll(void)
{
    unsigned char id;
    if (NET_IS_CHIP(conn)) {
        int flags = ksock_status(NET_FD(conn));
        return flags < 0 ? -1 : flags & (NET_POLL_IN | NET_POLL_OUT | NET_POLL_HUP | NET_POLL_ERR);
    }
    id = (unsigned char)conn;
    if (require_connection() < 0)
        return -1;
    if (xact('P', 0, &id, 1) < 0)
        return operation_failed();
    if (lasterr != ST_OK)
        return status_error();
    if (rlen != 2)
        return invalid_reply();
    return rx[FRAME_HEADER + 1];
}

int net_shutdown_write(void)
{
    if (NET_IS_CHIP(conn)) {
        errno = ENOSYS;
        return -1;
    }
    if (require_connection() < 0)
        return -1;
    if (xact('D', conn, 0, 0) < 0)
        return operation_failed();
    return lasterr == ST_OK ? 0 : status_error();
}

int net_close(void)
{
    unsigned char id;
    if (NET_IS_CHIP(conn)) {
        int fd = NET_FD(conn);
        conn = 0;
        return close(fd);
    }
    id = (unsigned char)conn;
    if (!conn || pid != BANK_ID)
        return 0;
    conn = 0;
    maux_sock_nonblock(id, 0);
    if (xact('C', id, 0, 0) < 0) {
        synced = 0;
        return -1;
    }
    return lasterr == ST_OK || lasterr == ST_NOT_CONNECTED ? 0 : status_error();
}
