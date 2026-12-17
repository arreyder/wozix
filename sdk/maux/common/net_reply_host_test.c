/* Host test for the net.c reply-offset contract in net_ping.c and
 * net_resolve.c (A2-678).
 *
 * net.c:440 maux_net_reply() ALREADY strips the FujiNet status byte:
 *
 *     int maux_net_reply(const unsigned char **out)
 *     {
 *         if (rlen < 1) return -1;
 *         *out = rx + FRAME_HEADER + 1;   // <-- skips StSuccess
 *         return (int)(rlen - 1);
 *     }
 *
 * so the payload the callers see starts at rttLo (ping) or at the first
 * address character (resolve) -- NOT at a status byte. This test compiles the
 * SHIPPED net_ping.c and net_resolve.c against a fake maux_net_reply() with
 * exactly those semantics and checks the offsets. Before A2-678, net_ping
 * read reply[1]|reply[2]<<8 (rttHi|ip0<<8: an ICMP reply of 4.2.2.1 read as
 * 1024 ms) and net_resolve started at index 1 (chopping the first digit).
 *
 *   cc -std=c99 -Wall -Wextra -Werror -O0 -I sdk/maux/include -I sdk/maux/common \
 *     -o /tmp/net_reply_host sdk/maux/common/net_reply_host_test.c \
 *     sdk/maux/common/net_ping.c sdk/maux/common/net_resolve.c && /tmp/net_reply_host
 *
 * Exit 0 iff every offset and count is exact. No MAME, no emulator.
 */
#include <stdio.h>
#include <string.h>

#include "internal.h"
#include "../include/net.h"
#include <kstat.h>
#include <ksock.h>

int _errno;                /* sdk/maux/include/errno.h: errno -> _errno off-CC65 */
unsigned char __oserror;   /* internal.h's non-CC65 OSERROR */

/* ---- fake net.c bridge, byte-for-byte the net.c:440 semantics ------------- */
static unsigned char g_reply[512];
static int g_reply_len;
static int g_status = 1;   /* FujiNet ST_OK / StSuccess */

int maux_net_reply(const unsigned char **out)
{
    if (g_reply_len < 1)
        return -1;
    *out = g_reply;        /* net.c:440 hands back rx + FRAME_HEADER + 1 */
    return g_reply_len;    /* ... and rlen - 1 */
}

int maux_xact(unsigned char cmd, unsigned char id, const void *p, unsigned char n)
{
    (void)cmd; (void)id; (void)p; (void)n;
    return 0;
}

int maux_lasterr(void) { return g_status; }
int maux_status_error(void) { return -1; }

/* -------------------------------------------------------------------------- */
static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

static void reply_set(const unsigned char *p, int n)
{
    memcpy(g_reply, p, (size_t)n);
    g_reply_len = n;
    g_status = 1;
}

static void test_ping_icmp(void)
{
    /* The owner's live vector: rtt 12 ms from 4.2.2.1. The old offsets read
     * reply[1]|reply[2]<<8 = rttHi(0)|ip0(4)<<8 = 1024 ms and left ip4 empty. */
    const unsigned char r[] = { 12, 0, 4, 2, 2, 1 };
    unsigned int rtt = 99;
    unsigned char ip[4] = { 0, 0, 0, 0 };
    int has = -1;

    reply_set(r, (int)sizeof r);
    check(net_ping_ex("4.2.2.1", &rtt, ip, &has) == 0, "ping: ICMP reply returns 0");
    check(rtt == 12, "ping: RTT is reply[0]|reply[1]<<8 (12, not the 1024 bug)");
    check(has == 1 && ip[0] == 4 && ip[1] == 2 && ip[2] == 2 && ip[3] == 1,
          "ping: IPv4 is reply[2..5] (4.2.2.1)");
}

static void test_ping_tcp(void)
{
    /* A TCP probe carries only the 2-byte RTT prefix; no address. */
    const unsigned char r[] = { 0x2C, 0x01 };
    unsigned int rtt = 99;
    unsigned char ip[4] = { 7, 7, 7, 7 };
    int has = -1;

    reply_set(r, (int)sizeof r);
    check(net_ping_ex("host:80", &rtt, ip, &has) == 0, "ping: TCP reply returns 0");
    check(rtt == 300, "ping: TCP RTT 300 ms");
    check(has == 0, "ping: TCP reply reports no IPv4");
}

static void test_ping_short(void)
{
    const unsigned char r[] = { 0x05 };
    unsigned int rtt = 99;
    int has = -1;

    reply_set(r, (int)sizeof r);
    check(net_ping_ex("host", &rtt, 0, &has) == 0, "ping: 1-byte reply still returns 0");
    check(rtt == 99, "ping: a <2-byte reply leaves RTT untouched");
    check(has == 0, "ping: a <6-byte reply reports no IPv4");
}

static void test_ping_failure(void)
{
    const unsigned char r[] = { 12, 0, 4, 2, 2, 1 };
    unsigned int rtt = 0;

    reply_set(r, (int)sizeof r);
    g_status = 2; /* a non-success FujiNet status */
    check(net_ping_ex("4.2.2.1", &rtt, 0, 0) < 0, "ping: a failure status returns <0");
}

static void test_resolve_multi(void)
{
    const char payload[] = "93.184.216.34\0example.com";
    char out[128];

    reply_set((const unsigned char *)payload, (int)sizeof payload); /* includes trailing NUL */
    memset(out, 0xAA, sizeof out);
    check(net_resolve("example.com", out, sizeof out) == 2,
          "resolve: two addresses are counted");
    check(strcmp(out, "93.184.216.34") == 0,
          "resolve: the first address keeps its leading digit (index 0, not 1)");
    check(strcmp(out + strlen(out) + 1, "example.com") == 0,
          "resolve: the second address follows the NUL");
}

static void test_resolve_single(void)
{
    const char payload[] = "10.77.0.2";
    char out[64];

    reply_set((const unsigned char *)payload, (int)sizeof payload);
    memset(out, 0xAA, sizeof out);
    check(net_resolve("maux.local", out, sizeof out) == 1, "resolve: one address is counted");
    check(strcmp(out, "10.77.0.2") == 0, "resolve: a single address is intact");
}

static void test_resolve_empty(void)
{
    char out[16];

    g_reply_len = 0;
    g_status = 1;
    check(net_resolve("nope.invalid", out, sizeof out) < 0,
          "resolve: an empty reply is an error");
}

/* ---- link stubs for net_ping.c's unused chip path ------------------------
 * This fixture decodes reply payloads; the timeout/connect loop needs the
 * tick counter and the chip status, so provide inert host definitions. */
int maux_tick(struct maux_tickinfo *out)
{
    if (out) {
        out->mode = 0;
        out->ticks = 0;
    }
    return 0;
}

int ksock_status(int fd)
{
    (void)fd;
    return KSOCK_CONN;
}

int ksock_open(int type, const unsigned char *ip, unsigned port, unsigned flags)
{
    (void)type; (void)ip; (void)port; (void)flags;
    return -1;
}

int maux_poll(unsigned char mask, unsigned long until)
{
    (void)mask; (void)until;
    return 0;
}

int main(void)
{
    test_ping_icmp();
    test_ping_tcp();
    test_ping_short();
    test_ping_failure();
    test_resolve_multi();
    test_resolve_single();
    test_resolve_empty();
    printf("net_reply_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
