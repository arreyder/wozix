/* Host unit tests for the A2-1546 netstat W5100 summary formatting
 * (pure C; no SDK, no chip).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux netstat_core_host_test.c
 *
 * The fixture is an 18-byte socket register block as the tool reads it:
 * MR CMDR IR SR PORT(2) DHAR(6) DIPR(4) DPORT(2). */
#include <stdio.h>
#include <string.h>

#include "netstat_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

static void expect(const char *want, unsigned n, const unsigned char *snap)
{
    char got[64];

    netstat_fmt_sock(n, snap, got, sizeof got);
    ++checks;
    if (strcmp(got, want) != 0) {
        ++fails;
        printf("FAIL: want \"%s\", got \"%s\"\n", want, got);
    } else {
        printf("ok: %s\n", got);
    }
}

static void sock(unsigned char *s, unsigned char mr, unsigned char sr,
                 unsigned port, const unsigned char *ip, unsigned peer_port)
{
    memset(s, 0, NS_SNAP);
    s[0] = mr;
    s[3] = sr;
    s[4] = (unsigned char)(port >> 8);
    s[5] = (unsigned char)port;
    if (ip) {
        memcpy(s + 12, ip, 4);
        s[16] = (unsigned char)(peer_port >> 8);
        s[17] = (unsigned char)peer_port;
    }
}

int main(void)
{
    static const unsigned char peer[4] = {10, 42, 0, 1};
    unsigned char s[NS_SNAP];
    char out[64];

    sock(s, 1, 0x00, 23, peer, 52031);
    expect("  sock0: closed", 0, s);

    sock(s, 1, 0x13, 23, 0, 0);
    expect("  sock1: tcp init port 23", 1, s);

    sock(s, 1, 0x14, 23, 0, 0);
    expect("  sock2: tcp listen port 23", 2, s);

    sock(s, 1, 0x17, 23, peer, 52031);
    expect("  sock3: tcp established port 23 <- 10.42.0.1:52031", 3, s);

    sock(s, 1, 0x17, 23, 0, 0);
    expect("  sock0: tcp established port 23", 0, s);

    sock(s, 1, 0x15, 0, 0, 0);
    expect("  sock1: tcp syn-sent", 1, s);

    sock(s, 1, 0x1C, 23, peer, 52031);
    expect("  sock2: tcp close-wait port 23 <- 10.42.0.1:52031", 2, s);

    sock(s, 2, 0x22, 7777, 0, 0);
    expect("  sock3: udp port 7777", 3, s);

    sock(s, 4, 0x42, 0, 0, 0);
    expect("  sock0: mac-raw", 0, s);

    sock(s, 2, 0x5F, 0, 0, 0);
    expect("  sock1: pppoe", 1, s);

    sock(s, 1, 0x77, 23, 0, 0);
    expect("  sock2: tcp sr=0x77", 2, s);

    sock(s, 0, 0x13, 0, 0, 0);
    expect("  sock3: - init", 3, s);

    /* A truncated buffer stays NUL-terminated instead of running over. */
    sock(s, 1, 0x17, 23, peer, 52031);
    netstat_fmt_sock(0, s, out, sizeof out);
    memset(s, 0, NS_SNAP);
    check(out[sizeof out - 1] == '\0',
          "the formatted line is NUL-terminated in a 64-byte buffer");

    check(strstr(netstat_chip_absent(NS_ABSENT_NO_OP), "unavailable") != 0,
          "no-op fallback names the missing kernel op");
    check(strstr(netstat_chip_absent(NS_ABSENT_NO_CHIP), "absent") != 0,
          "no-chip fallback says absent");
    check(strstr(netstat_chip_absent(NS_ABSENT_NO_SLOT), "no chip found") != 0,
          "no-slot fallback says no chip was found");
    check(strcmp(netstat_chip_absent(NS_ABSENT_NO_OP),
                 netstat_chip_absent(NS_ABSENT_NO_CHIP)) != 0,
          "the fallbacks are distinct lines");

    printf("netstat_core: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
