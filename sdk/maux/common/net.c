/* Protocol v2 over the kernel's interrupt-driven SSC receive ring. */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "internal.h"
#include "../include/net.h"

#define SYS_NET 28
#define NET_INIT 0
#define NET_AVAIL 1
#define NET_LOCK 2
#define NET_UNLOCK 3
#define NET_FLUSH 4
#define NET_STATS 5

#define FRAME_FLAG 0x7E
#define FRAME_ESC 0x7D
#define FRAME_CREDIT 0x16
#define FRAME_HEADER 6
#define FRAME_OVERHEAD (FRAME_HEADER + 2)
#define MAX_PAYLOAD 192
#define MAX_READ 128
#define FRAME_TIMEOUT 480u       /* 60 Hz ticks for one paced serial exchange */
#define FRAME_ATTEMPTS 4
#define STREAM_TIMEOUT 1800u     /* maximum wait for remote progress */
#define ST_OK 1
#define ST_EOF 136
#define ST_TIMEOUT 138
#define ST_RESET 204

static volatile unsigned char *acia;
static int rxfd = -1;
static unsigned char pid, seq, epoch, conn, lasterr;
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

static int timeout(void)
{
    lasterr = ST_TIMEOUT;
    errno = EIO;
    return -1;
}

static int pause_until(unsigned start, unsigned ticks)
{
    if ((unsigned)((unsigned)clock() - start) >= ticks)
        return timeout();
    return usleep(16000UL);         /* one scheduler tick */
}

static int lock_line(void)
{
    clock_t now = clock();
    if (now == (clock_t)-1)
        return -1;
    while (serial_call(NET_LOCK, 0) < 0) {
        if (OSERROR != MAUX_ERR_AGAIN || pause_until((unsigned)now, FRAME_TIMEOUT) < 0)
            return -1;
    }
    return 0;
}

static int init_line(void)
{
    int slot;
    if (acia)
        return 0;
    slot = serial_call(NET_INIT, 0x1E); /* 9600 baud, 8N1 */
    if (slot < 0)
        return -1;
    rxfd = open("/dev/ttya0", O_RDONLY);
    if (rxfd < 0)
        return -1;
    acia = (volatile unsigned char *)(0xC088 + slot * 16);
    return 0;
}

static unsigned crc16(const unsigned char *p, unsigned char n)
{
    unsigned crc = 0xFFFF;
    unsigned char i;
    while (n--) {
        crc ^= (unsigned)*p++ << 8;
        for (i = 0; i < 8; ++i)
            crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
    }
    return crc;
}

static int putb(unsigned char b)
{
    unsigned polls = 0;
    while (!(acia[1] & 0x10)) {
        /* At 9600 baud a healthy transmitter is ready within 1042 cycles.
         * The CPU can be preempted while waiting. Bound a stuck card. */
        if (++polls == 4096)
            return timeout();
    }
    acia[0] = b;
    return 0;
}

static int send_frame(unsigned char len)
{
    unsigned char i, b;
    if (putb(FRAME_FLAG) < 0)
        return -1;
    for (i = 0; i < len; ++i) {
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

static int receive_frame(unsigned char cmd, unsigned char id)
{
    unsigned char in = 0, esc = 0, count = 0, b, i;
    unsigned start = (unsigned)clock();
    unsigned crc;
    int avail, n;
    static unsigned char chunk[8]; /* limit work in each interrupt-masked read */
    if (putb(FRAME_CREDIT) < 0)
        return -1;
    for (;;) {
        avail = serial_call(NET_AVAIL, 0);
        if (avail < 0)
            return -1;
        if (!avail) {
            if (pause_until(start, FRAME_TIMEOUT) < 0)
                return -1;
            continue;
        }
        if ((unsigned)((unsigned)clock() - start) >= FRAME_TIMEOUT)
            return timeout();
        n = read(rxfd, chunk, sizeof chunk);
        if (n < 0)
            return -1;
        for (i = 0; i < n; ++i) {
            b = chunk[i];
            if (b == 0x11 || b == 0x13)
                continue;
            if (b == FRAME_FLAG) {
                if (in && !esc && count > FRAME_OVERHEAD && rx[0] == 0x21 && rx[1] == pid
                    && rx[2] == seq && rx[3] == (cmd | 0x80) && rx[4] == id) {
                    crc = crc16(rx, count - 2);
                    if (crc == ((unsigned)rx[count - 2] << 8 | rx[count - 1])) {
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
        if (putb(FRAME_CREDIT) < 0)
            return -1;
    }
}

static int exchange(unsigned char cmd, unsigned char id, const void *p, unsigned char n)
{
    unsigned crc;
    unsigned char attempt, end = FRAME_HEADER + n;
    tx[0] = 0x21;               /* version 2, network service 1 */
    tx[1] = pid;
    tx[2] = ++seq;
    tx[3] = cmd;
    tx[4] = id;
    tx[5] = epoch;
    if (n)
        memcpy(tx + FRAME_HEADER, p, n);
    crc = crc16(tx, end);
    tx[end] = crc >> 8;
    tx[end + 1] = (unsigned char)crc;
    for (attempt = 0; attempt < FRAME_ATTEMPTS; ++attempt) {
        lasterr = 0;
        if (serial_call(NET_FLUSH, 0) < 0)
            return -1;
        ++nframes;
        if (send_frame(end + 2) < 0)
            return -1;
        if (receive_frame(cmd, id) == 0) {
            if (cmd == 'H')
                epoch = rx[5];
            else if (rx[5] != epoch) {
                lasterr = ST_RESET;
                epoch = conn = 0;
            }
            return 0;
        }
        if (lasterr != ST_TIMEOUT)
            return -1;
    }
    return -1;
}

static int status_error(void)
{
    switch (lasterr) {
    case 170: errno = ENOENT; break;
    case 167: errno = EACCES; break;
    case 165: errno = EINVAL; break;
    case 255: errno = ENOMEM; break;
    default: errno = EIO; break;
    }
    return -1;
}

static int xact(unsigned char cmd, unsigned char id, const void *p, unsigned char n)
{
    int r = -1, saved;
    unsigned char current = BANK_ID;
    lasterr = 0;
    if (current != pid) {
        pid = current;
        epoch = conn = 0;
    }
    if (lock_line() < 0)
        return -1;
    if (init_line() == 0 && (epoch || (exchange('H', 0, 0, 0) == 0 && lasterr == ST_OK)))
        r = exchange(cmd, id, p, n);
    else if (lasterr && lasterr != ST_TIMEOUT)
        status_error();
    saved = errno;
    serial_call(NET_UNLOCK, 0);
    errno = saved;
    return r;
}

unsigned char net_error(void)
{
    return lasterr;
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

int net_status(struct net_status *st)
{
    if (xact('S', conn, 0, 0) < 0)
        return -1;
    if (lasterr != ST_OK)
        return status_error();
    if (rlen != 7)
        return invalid_reply();
    st->avail = rx[7] | (unsigned)rx[8] << 8;
    st->connected = rx[9] == 1;
    st->error = rx[10];
    return 0;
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
    if (pid == BANK_ID && conn && net_close() < 0)
        return -1;
    p[0] = 4;                   /* read (HTTP GET) */
    memcpy(p + 1, spec, n);
    if (xact('O', 0, p, (unsigned char)(n + 1)) < 0)
        return -1;
    if (lasterr != ST_OK)
        return status_error();
    if (rlen != 2 || !rx[7])
        return invalid_reply();
    conn = rx[7];
    start = (unsigned)clock();
    do {
        if (net_status(&st) < 0)
            break;
        if (rx[9] != 0)          /* beyond the connecting state, even an empty body */
            return 0;
    } while (pause_until(start, STREAM_TIMEOUT) == 0);
    saved = errno;
    error = lasterr;
    if (conn)
        net_close();
    lasterr = error;
    errno = saved;
    return -1;
}

int net_read(void *buf, unsigned n)
{
    unsigned char want = n > MAX_READ ? MAX_READ : (unsigned char)n;
    unsigned start = (unsigned)clock();
    if (!n)
        return 0;
    do {
        if (xact('R', conn, &want, 1) < 0)
            return -1;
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
    } while (pause_until(start, STREAM_TIMEOUT) == 0);
    return -1;
}

int net_write(const void *buf, unsigned n)
{
    unsigned char count = n > MAX_PAYLOAD ? MAX_PAYLOAD : (unsigned char)n;
    if (!n)
        return 0;
    if (xact('W', conn, buf, count) < 0)
        return -1;
    if (lasterr != ST_OK)
        return status_error();
    if (rlen != 2 || rx[7] > count)
        return invalid_reply();
    return rx[7];
}

int net_close(void)
{
    int r;
    if (!conn || pid != BANK_ID)
        return 0;
    r = xact('C', conn, 0, 0);
    if (r < 0)
        return -1;
    if (lasterr == ST_OK || lasterr == ST_RESET || lasterr == 207)
        conn = 0;
    return lasterr == ST_OK ? 0 : status_error();
}
