/* Host test for sdk/maux/common/net_udp.c (N13 syslog CmdSendU client).
 *
 * Compiles the real file with the serial layer stubbed out (xact records
 * the exact over-the-wire frame; status_error maps like the real one),
 * verifying fail-closed validation, the host\\0datagram layout, and the
 * 192-byte frame bound. Gateway delivery is covered separately by the
 * netgw loopback E2E (internal/netgw/udp_test.go); the full guest path
 * (serial + real gateway) is MAME-domain.
 *
 * Build & run from the repo root (maux SDK headers win via -I; the empty
 * __fastcall__ keeps internal.h compiling under hosted gcc):
 *   cc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include \
 *     -D'__fastcall__=' -o /tmp/net_udp_host_test \
 *     apps/maux/net_udp_host_test.c sdk/maux/common/net_udp.c \
 *   && /tmp/net_udp_host_test
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* --- stubs for the net.c serial layer (internal.h decls, defined here) --- */
unsigned char lasterr;
int _errno;                           /* maux errno is a plain SDK global (llvm block, no __CC65__) */
static unsigned char xact_cmd, xact_id;
static unsigned char xact_buf[256];
static unsigned int xact_n;
static int xact_r;
int xact(unsigned char cmd, unsigned char id, const void *p, unsigned char n)
{
    xact_cmd = cmd;
    xact_id = id;
    xact_n = n;
    memcpy(xact_buf, p, n);
    return xact_r;
}
int status_error(void)
{
    errno = EIO;
    return -1;
}

int net_send_udp(const char *hostport, const void *data, unsigned int len);

static int failures;

#define CHECK(c, what) do { \
    if (c) { printf("ok: %s\n", what); } \
    else { printf("FAIL: %s\n", what); ++failures; } \
} while (0)

int main(void)
{
    /* Exact fit: 187-char host + NUL + 4-byte payload = 192. */
    static char host187[188];
    /* Host alone overflows: 191 chars + NUL already exceeds the frame. */
    static char host191[192];
    memset(host187, 'h', 187);
    memset(host191, 'h', 191);
    host187[187] = '\0';
    host191[191] = '\0';

    /* NULL / empty / NULL-data fail closed with EINVAL. */
    xact_r = 0;
    errno = 0;
    lasterr = 1;                /* gateway would reply StSuccess (St_OK) */
    CHECK(net_send_udp(0, "x", 1) < 0 && errno == EINVAL, "NULL host rejects EINVAL");
    CHECK(net_send_udp("", "x", 1) < 0 && errno == EINVAL, "empty host rejects EINVAL");
    CHECK(net_send_udp("h", 0, 1) < 0 && errno == EINVAL, "NULL data rejects EINVAL");

    /* Exact-fit frame: 'U'/0, 192 bytes, host NUL data layout. */
    lasterr = 1;
    CHECK(net_send_udp(host187, "abcd", 4) == 0, "187+1+4 = 192 exact fit sends");
    CHECK(xact_cmd == 'U' && xact_id == 0 && xact_n == 192, "frame is U/0/192");
    CHECK(memcmp(xact_buf, host187, 187) == 0 && xact_buf[187] == 0
        && memcmp(xact_buf + 188, "abcd", 4) == 0, "layout is host NUL data");

    /* 193rd byte rejected either way; nothing partially sent. */
    CHECK(net_send_udp(host191, "a", 1) < 0 && errno == ENAMETOOLONG, "oversized host rejects ENAMETOOLONG");
    CHECK(net_send_udp(host187, "abcde", 5) < 0 && errno == EINVAL, "193rd byte rejected EINVAL");

    /* Gateway refusal propagates (xact -1 -> status_error path). */
    xact_r = -1;
    errno = 0;
    CHECK(net_send_udp("h:1", "x", 1) < 0 && errno == EIO, "xact failure propagates");

    if (failures)
        printf("net_udp-host-test: %d FAILURES\n", failures);
    else
        printf("net_udp-host-test: ALL PASS\n");
    return failures != 0;
}
