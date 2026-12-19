/* A2-1323 ROCK-59 `ksock_udp_reply` host harness.
 *
 * Compiles the pinned a2-1321 `sdk/maux/common/ksock.c` and
 * `net_udp.c` (textually included from copies placed beside this file)
 * plus the real `osmaperrno.c` (separate object) and drives them over a
 * scripted stdin protocol. It also carries a transcription of the
 * A2-1296 `w5100.drv` UDP framing rules from the pinned
 * `os/maux/direct/drv/w5100.s` (SK_CAP 512 TCP bytes per call,
 * SK_UDP_CAP 2048 UDP datagram bytes, whole-datagram-or-EINVAL for a
 * UDP write, read destination pointed at the datagram sender, short
 * read drops the rest, zero-length datagram consumes its header).
 *
 * Ops (each emits one `R` line; the Rust reference model emits the
 * same line for the same input):
 *   O <res> <type> <a0> <a1> <a2> <a3> <port> <lport>   ksock_open
 *   L <res> <lport>                                     ksock_listen
 *   A <nb> <pollf> <r1> <r2> <fd>                       ksock_accept
 *   S <res> <fd>                                        ksock_status
 *   U <xret> <status> <hphex> <len> <nulldata>          net_send_udp
 *   D <proto> <len> <buf>                               sk_checkbuf cap
 *   W <proto> <len> <room>                              sk_write
 *   G <dgram> <caller> <ip0..3> <port>                  sk_read UDP
 *   Q <buffered> <caller>                               sk_read TCP
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>

#include "internal.h"
#include <ksock.h>

int _errno;
unsigned char __oserror;
unsigned char lasterr = 1;

/* ---- scripted phase state ---- */
static unsigned g_res;
static int g_nb;
static int g_pollf;
static unsigned g_acc[3];
static int g_accn, g_acci, g_calls, g_polls;
static int g_xact_ret;
static unsigned char g_xact_cmd;
static unsigned g_xact_n;
static unsigned char g_xact_data[264];
static unsigned char g_parm[6];

#include "ksock.c"
#include "net_udp.c"

unsigned __fastcall__ maux_syscall_a(unsigned char call, void *parm)
{
    unsigned char *p = (unsigned char *)parm;
    (void)call;
    memcpy(g_parm, p, 6);
    if (p[0] == NETOP_ACCEPT) {
        unsigned r = g_acci < g_accn ? g_acc[g_acci] : 0xFFFFFFFFu;
        g_acci++;
        g_calls++;
        return r;
    }
    return g_res;
}

int maux_nb_get(int fd)
{
    (void)fd;
    return g_nb;
}

int maux_poll(unsigned char mask, unsigned long deadline)
{
    (void)mask;
    (void)deadline;
    g_polls++;
    if (g_pollf) {
        errno = EIO;
        return -1;
    }
    return 0;
}

int xact(unsigned char cmd, unsigned char id, const void *p, unsigned char n)
{
    g_xact_cmd = cmd;
    g_xact_n = n;
    memcpy(g_xact_data, p, n);
    (void)id;
    return g_xact_ret;
}

int status_error(void)
{
    errno = EIO;
    return -1;
}

/* ---- A2-1296 w5100.drv transcription (kur-udp-cap / kur-tcp-cap) ---- */
#define SK_CAP 512
#define SK_UDP_CAP 2048
#define KUR_BUF 0x3000u /* a valid caller buffer for the write/read models */

static unsigned kur_cap(unsigned proto)
{
    return proto == 2 ? SK_UDP_CAP : SK_CAP;
}

/* Returns 1 when the carry is set (bad buffer); else want = min(len, cap). */
static int kur_checkbuf(unsigned proto, unsigned buf, unsigned len, unsigned *want)
{
    if (buf < 0x200u || buf > 0xBFFFu || buf + len > 0xC000u)
        return 1;
    *want = len < kur_cap(proto) ? len : kur_cap(proto);
    return 0;
}

/* 0 ok (moved), 1 EINVAL, 2 EAGAIN. */
static int kur_write(unsigned proto, unsigned len, unsigned room, unsigned *moved)
{
    unsigned want = 0;
    if (len == 0) {
        *moved = 0;
        return 0;
    }
    if (kur_checkbuf(proto, KUR_BUF, len, &want))
        return 1;
    if (proto == 2) {
        if (len != want) /* a datagram goes whole or not at all */
            return 1;
        if (room < want)
            return 2;
        *moved = want;
        return 0;
    }
    if (want == 0 || room == 0)
        return 2;
    *moved = room < want ? room : want;
    return 0;
}

/* UDP read: moved = min(caller, cap, datagram), the rest is dropped,
 * and the socket destination becomes the datagram sender. */
static int kur_read_udp(unsigned dgram, unsigned caller, const unsigned char *ip,
                        unsigned port, unsigned *moved, unsigned *drop,
                        unsigned char peer[6])
{
    unsigned want = 0;
    if (caller == 0) { /* sk_nothing: nothing armed, header untouched */
        *moved = 0;
        *drop = 0;
        return 1;
    }
    kur_checkbuf(2, KUR_BUF, caller, &want);
    *moved = want < dgram ? want : dgram;
    *drop = dgram - *moved;
    memcpy(peer, ip, 4);
    peer[4] = (unsigned char)(port >> 8);
    peer[5] = (unsigned char)port;
    return 0;
}

static int kur_read_tcp(unsigned buffered, unsigned caller, unsigned *moved)
{
    unsigned want = 0;
    if (caller == 0) {
        *moved = 0;
        return 1;
    }
    kur_checkbuf(1, KUR_BUF, caller, &want);
    *moved = want < buffered ? want : buffered;
    return 0;
}

/* Transcription of the net_ping_ex reply offsets pinned by
 * net_reply_host_test.c (A2-678): rtt = reply[0] | reply[1]<<8 for a
 * >=2-byte reply, IPv4 = reply[2..5] for a >=6-byte reply, and a
 * non-success status fails without touching the outputs. */
static int kur_reply(unsigned len, unsigned status, const unsigned char r[6],
                     unsigned *rtt, int *has, unsigned char ip[4])
{
    *rtt = 99;
    *has = 0;
    if (status != 1)
        return -1;
    if (len >= 2)
        *rtt = (unsigned)r[0] | ((unsigned)r[1] << 8);
    if (len >= 6) {
        *has = 1;
        memcpy(ip, r + 2, 4);
    }
    return 0;
}

/* ---- helpers ---- */
static unsigned char kur_pat(unsigned i)
{
    return (unsigned char)(i * 7u + 3u);
}

static int kur_hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static void kur_hexout(const unsigned char *p, unsigned n, char *out)
{
    static const char h[] = "0123456789abcdef";
    unsigned i;
    if (n == 0) {
        out[0] = '-';
        out[1] = '\0';
        return;
    }
    for (i = 0; i < n; i++) {
        out[2 * i] = h[p[i] >> 4];
        out[2 * i + 1] = h[p[i] & 15];
    }
    out[2 * n] = '\0';
}

int main(void)
{
    char line[2048];
    while (fgets(line, sizeof line, stdin)) {
        char op[4] = {0};
        if (sscanf(line, "%3s", op) != 1)
            continue;
        if (!strcmp(op, "O") || !strcmp(op, "L")) {
            unsigned res, a0, a1, a2, a3, port, lport;
            int type;
            int ret;
            g_parm[0] = g_parm[1] = 0;
            if (!strcmp(op, "O")) {
                if (sscanf(line, "%*s %u %d %u %u %u %u %u %u", &res, &type, &a0,
                           &a1, &a2, &a3, &port, &lport) != 8)
                    continue;
                {
                    unsigned char addr[4] = {(unsigned char)a0, (unsigned char)a1,
                                             (unsigned char)a2, (unsigned char)a3};
                    g_res = res;
                    errno = 999;
                    ret = ksock_open(type, addr, port, lport);
                }
                printf("R o ret=%d errno=%d call=%u op=%u type=%d block=", ret, errno,
                       28u, g_parm[0], (int)g_parm[1]);
            } else {
                if (sscanf(line, "%*s %u %u", &res, &lport) != 2)
                    continue;
                g_res = res;
                errno = 999;
                ret = ksock_listen(lport);
                printf("R l ret=%d errno=%d call=%u op=%u type=%d block=", ret, errno,
                       28u, g_parm[0], (int)g_parm[1]);
            }
            {
                int i;
                for (i = 0; i < 8; i++)
                    printf("%s%u", i ? "," : "", block[i]);
                printf(" ptrmatch=%d\n",
                       (g_parm[2] | ((unsigned)g_parm[3] << 8)) ==
                               (unsigned)((unsigned long)(unsigned char *)block & 0xFFFFu)
                           ? 1
                           : 0);
            }
        } else if (!strcmp(op, "S")) {
            unsigned res, fd;
            int ret;
            if (sscanf(line, "%*s %u %u", &res, &fd) != 2)
                continue;
            g_res = res;
            errno = 999;
            ret = ksock_status((int)fd);
            printf("R s ret=%d errno=%d call=%u op=%u fd=%u\n", ret, errno, 28u,
                   g_parm[0], fd);
        } else if (!strcmp(op, "A")) {
            unsigned r1, r2, fd;
            int nb, pollf, ret;
            if (sscanf(line, "%*s %d %d %u %u %u", &nb, &pollf, &r1, &r2, &fd) != 5)
                continue;
            g_nb = nb;
            g_pollf = pollf;
            g_acc[0] = r1;
            g_acc[1] = r2;
            g_acc[2] = 0x0003u;
            g_accn = 3;
            g_acci = 0;
            g_calls = 0;
            g_polls = 0;
            errno = 999;
            ret = ksock_accept((int)fd);
            {
                int i;
                printf("R a ret=%d errno=%d calls=%d polls=%d seq=", ret, errno, g_calls,
                       g_polls);
                for (i = 0; i < g_acci; i++)
                    printf("%s%u", i ? "," : "", g_acc[i]);
                printf(" fd=%u\n", fd);
            }
        } else if (!strcmp(op, "U")) {
            unsigned xret, status, len, nulldata, i;
            char hphex[1024];
            char hp[512];
            char frame[640];
            static unsigned char data[512];
            int ret;
            if (sscanf(line, "%*s %u %u %1023s %u %u", &xret, &status, hphex, &len,
                       &nulldata) != 5)
                continue;
            if (!strcmp(hphex, "-")) { /* the empty hostport */
                hp[0] = '\0';
            } else {
                unsigned hlen = (unsigned)strlen(hphex);
                if (hlen >= sizeof hp * 2 || (hlen & 1))
                    continue;
                for (i = 0; i < hlen / 2; i++) {
                    int hi = kur_hexval(hphex[2 * i]);
                    int lo = kur_hexval(hphex[2 * i + 1]);
                    if (hi < 0 || lo < 0)
                        break;
                    hp[i] = (char)((hi << 4) | lo);
                }
                hp[i] = '\0';
            }
            for (i = 0; i < sizeof data; i++)
                data[i] = kur_pat(i);
            g_xact_ret = (int)xret;
            g_xact_cmd = 0;
            g_xact_n = 0;
            lasterr = (unsigned char)status;
            errno = 999;
            ret = net_send_udp(hp, (nulldata && len == 0) ? 0 : data, len);
            kur_hexout(g_xact_data, g_xact_cmd ? g_xact_n : 0, frame);
            printf("R u ret=%d errno=%d xcmd=%u xlen=%u hp=%s frame=%s\n", ret, errno,
                   (unsigned)g_xact_cmd, g_xact_cmd ? g_xact_n : 0, hp, frame);
        } else if (!strcmp(op, "D")) {
            unsigned proto, len, buf, want = 0;
            int carry;
            if (sscanf(line, "%*s %u %u %u", &proto, &len, &buf) != 3)
                continue;
            carry = kur_checkbuf(proto, buf, len, &want);
            printf("R d carry=%d want=%u\n", carry, carry ? 0u : want);
        } else if (!strcmp(op, "W")) {
            unsigned proto, len, room, moved = 0;
            int r;
            if (sscanf(line, "%*s %u %u %u", &proto, &len, &room) != 3)
                continue;
            r = kur_write(proto, len, room, &moved);
            printf("R w code=%s moved=%u\n",
                   r == 0 ? "ok" : (r == 1 ? "einval" : "eagain"),
                   r == 0 ? moved : 0u);
        } else if (!strcmp(op, "G")) {
            unsigned dgram, caller, port, moved = 0, drop = 0;
            unsigned a0, a1, a2, a3;
            unsigned char ip[4];
            unsigned char peer[6] = {0, 0, 0, 0, 0, 0};
            int nothing;
            if (sscanf(line, "%*s %u %u %u %u %u %u %u", &dgram, &caller, &a0, &a1,
                       &a2, &a3, &port) != 7)
                continue;
            ip[0] = (unsigned char)a0;
            ip[1] = (unsigned char)a1;
            ip[2] = (unsigned char)a2;
            ip[3] = (unsigned char)a3;
            nothing = kur_read_udp(dgram, caller, ip, port, &moved, &drop, peer);
            printf("R g code=%s moved=%u drop=%u peer=", nothing ? "nothing" : "ok",
                   moved, drop);
            if (nothing)
                printf("-\n");
            else
                printf("%u,%u,%u,%u,%u,%u\n", peer[0], peer[1], peer[2], peer[3],
                       peer[4], peer[5]);
        } else if (!strcmp(op, "Q")) {
            unsigned buffered, caller, moved = 0;
            int nothing;
            if (sscanf(line, "%*s %u %u", &buffered, &caller) != 2)
                continue;
            nothing = kur_read_tcp(buffered, caller, &moved);
            printf("R q code=%s moved=%u\n", nothing ? "nothing" : "ok", moved);
        } else if (!strcmp(op, "K")) {
            unsigned len, status, b0, b1, b2, b3, b4, b5, rtt = 0;
            unsigned char rep[6], ip[4] = {0, 0, 0, 0};
            int has = 0, ret;
            if (sscanf(line, "%*s %u %u %u %u %u %u %u %u", &len, &status, &b0, &b1,
                       &b2, &b3, &b4, &b5) != 8)
                continue;
            rep[0] = (unsigned char)b0;
            rep[1] = (unsigned char)b1;
            rep[2] = (unsigned char)b2;
            rep[3] = (unsigned char)b3;
            rep[4] = (unsigned char)b4;
            rep[5] = (unsigned char)b5;
            ret = kur_reply(len, status, rep, &rtt, &has, ip);
            printf("R k ret=%d rtt=%u has=%d ip=%u,%u,%u,%u\n", ret, rtt, has, ip[0],
                   ip[1], ip[2], ip[3]);
        }
        fflush(stdout);
    }
    return 0;
}
