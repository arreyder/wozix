/* Serial-gateway transport for include/net.h: A2MON framing ($7E, $7D
 * escapes, CRC-16/CCITT-FALSE over seq cmd len payload) to cmd/a2netgw,
 * on a 6551 polled directly. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "../include/net.h"

#ifdef __CC65__
#define SEI() __asm__("sei")
#define CLI() __asm__("cli")
#else
#define SEI() __asm__ volatile("sei")
#define CLI() __asm__ volatile("cli")
#endif

#define MAXP 250
static volatile unsigned char *acia;    /* $C088 + slot*16: data, stat, cmd, ctrl */
static unsigned char seq, lasterr;
static unsigned char tx[MAXP + 8], rx[MAXP + 5];    /* rx: seq cmd len payload crc, <= 255 */
static unsigned char rlen;
static unsigned long nframes;

static unsigned crc16(const unsigned char *p, unsigned n)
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

static void init(void)
{
    const char *s;
    unsigned char slot = 2;
    if (acia)
        return;
    if ((s = getenv("NETSSC")) != 0 && s[0] >= '1' && s[0] <= '7')
        slot = s[0] - '0';
    acia = (volatile unsigned char *)(0xC088 + slot * 16);
    acia[2] = 0x0B;             /* no parity, no echo, IRQs off, DTR on */
    acia[3] = 0x1E;             /* 9600 8N1, internal clock */
    (void)acia[0];
}

static void putb(unsigned char b)
{
    while (!(acia[1] & 0x10))   /* TDRE */
        ;
    acia[0] = b;
}

static void putesc(unsigned char b)
{
    if (b == 0x7E || b == 0x7D) {
        putb(0x7D);
        b ^= 0x20;
    }
    putb(b);
}

/* one byte, or -1 after ~1 s without one */
static int getb(void)
{
    unsigned n = 0;
    unsigned char k = 0;
    while (!(acia[1] & 0x08)) { /* RDRF */
        if (!++n && ++k == 8)
            return -1;
    }
    return acia[0];
}

/* send cmd+payload, wait for the reply; 0 or -1 (EIO after retries) */
static int xact(unsigned char cmd, const void *p, unsigned char n)
{
    unsigned crc;
    unsigned char tries, i, got, esc, want;
    int c;
    init();
    ++seq;
    tx[0] = seq;
    tx[1] = cmd;
    tx[2] = n;
    memcpy(tx + 3, p, n);
    crc = crc16(tx, n + 3u);
    tx[n + 3] = (unsigned char)crc;
    tx[n + 4] = crc >> 8;
    for (tries = 0; tries < 5; ++tries) {
        ++nframes;
        SEI();                  /* the 6551 has no FIFO: no gaps while receiving */
        putb(0x7E);
        for (i = 0; i < n + 5u; ++i)
            putesc(tx[i]);
        got = esc = 0;
        want = 255;
        for (;;) {
            if ((c = getb()) < 0)
                break;
            if (c == 0x7E) {
                got = esc = 0;
                continue;
            }
            if (c == 0x7D) {
                esc = 1;
                continue;
            }
            if (esc) {
                c ^= 0x20;
                esc = 0;
            }
            if (got < sizeof rx)
                rx[got++] = (unsigned char)c;
            if (got == 3)
                want = rx[2] + 5;
            if (got == want)
                break;
        }
        CLI();
        if (got && got == want && rx[0] == seq && rx[1] == (cmd | 0x80)
            && crc16(rx, rx[2] + 3u) == (rx[rx[2] + 3] | (unsigned)rx[rx[2] + 4] << 8)) {
            rlen = rx[2];
            lasterr = rx[3];
            return 0;
        }
    }
    errno = EIO;
    return -1;
}

unsigned char net_error(void)
{
    return lasterr;
}

unsigned long net_frames(void)
{
    return nframes;
}

static int ok(void)
{
    if (lasterr == 1)
        return 0;
    errno = lasterr == 170 ? ENOENT : lasterr == 165 ? EINVAL : EIO;
    return -1;
}

int net_open(const char *spec)
{
    static unsigned char p[2 + 200];
    unsigned n = strlen(spec);
    if (n > 200) {
        errno = ENAMETOOLONG;
        return -1;
    }
    p[0] = 4;                   /* read (GET) */
    p[1] = 0;                   /* no translation */
    memcpy(p + 2, spec, n);
    if (xact('O', p, (unsigned char)(n + 2)) < 0)
        return -1;
    return ok();
}

int net_status(struct net_status *st)
{
    if (xact('S', 0, 0) < 0 || ok() < 0)
        return -1;
    st->avail = rx[4] | (unsigned)rx[5] << 8;
    st->connected = rx[6];
    st->error = rx[7];
    return 0;
}

int net_read(void *buf, unsigned n)
{
    unsigned char p[2];
    if (n > MAXP - 1)
        n = MAXP - 1;
    p[0] = (unsigned char)n;
    p[1] = n >> 8;
    if (xact('R', p, 2) < 0)
        return -1;
    if (lasterr == 136)
        return 0;               /* end of file */
    if (ok() < 0)
        return -1;
    memcpy(buf, rx + 4, rlen - 1u);
    return rlen - 1;
}

int net_write(const void *buf, unsigned n)
{
    if (n > MAXP)
        n = MAXP;
    if (xact('W', buf, (unsigned char)n) < 0 || ok() < 0)
        return -1;
    return n;
}

int net_close(void)
{
    if (xact('C', 0, 0) < 0)
        return -1;
    return ok();
}
