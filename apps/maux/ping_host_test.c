/* Host test for apps/maux/ping_fmt.h (pure ping CLI/stats core). A2-1249
 * adds the probe-path choice (W5100 chip vs serial gateway), the serial-console
 * guard and the refusal text: all pure, so they run here with no 6502.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/ping_host_test.c && ./a.out
 */
#include <stdio.h>
#include <string.h>

#include "ping_fmt.h"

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

int main(void)
{
    char t[PING_TARGET_MAX];
    struct ping_stats s;
    char line[160];

    /* target building: a bare host stays bare (the gateway does ICMP) */
    check(ping_build_target("example.com", 0, 0, t, sizeof t) == 0 &&
              strcmp(t, "example.com") == 0, "bare host is not given :80");
    check(ping_build_target("example.com", 0, 1, t, sizeof t) == 0 &&
              strcmp(t, "example.com:80") == 0, "-T appends the default :80");
    check(ping_build_target("example.com", "1514", 0, t, sizeof t) == 0 &&
              strcmp(t, "example.com:1514") == 0, "host + -p port");
    check(ping_build_target("203.0.113.5:2323", 0, 0, t, sizeof t) == 0 &&
              strcmp(t, "203.0.113.5:2323") == 0, "host:port");
    check(ping_build_target("", 0, 0, t, sizeof t) != 0, "empty host rejected");
    check(ping_build_target("a b", 0, 0, t, sizeof t) != 0, "space rejected");
    check(ping_build_target("a\tb", 0, 0, t, sizeof t) != 0, "tab rejected");
    check(ping_build_target("h", "0", 0, t, sizeof t) != 0, "port 0 rejected");
    check(ping_build_target("h", "65536", 0, t, sizeof t) != 0, "port 65536 rejected");
    check(ping_build_target("h", "x", 0, t, sizeof t) != 0, "non-numeric port rejected");
    check(ping_build_target("h:80", "81", 0, t, sizeof t) != 0, "host:port + -p rejected");
    check(ping_build_target("abcdefgh", 0, 0, t, 4) != 0, "bare-host overflow rejected");
    check(ping_build_target("h", "65535", 0, t, 4) != 0, "host:port overflow rejected");

    /* stats: 3 ok, 1 fail */
    ping_stats_init(&s);
    ping_stats_record_ok(&s, 5);
    ping_stats_record_ok(&s, 25);
    ping_stats_record_ok(&s, 15);
    ping_stats_record_fail(&s);
    check(s.tx == 4 && s.rx == 3, "tx/rx counts");
    check(ping_min_ms(&s) == 5 && s.max_ms == 25, "min/max");
    check(ping_avg_ms(&s) == 15, "avg = 45/3");
    check(ping_loss_pct(&s) == 25, "loss 1/4 = 25%");

    /* 0-rx safety */
    ping_stats_init(&s);
    ping_stats_record_fail(&s);
    ping_stats_record_fail(&s);
    check(ping_loss_pct(&s) == 100, "100% loss");
    check(ping_avg_ms(&s) == 0 && ping_min_ms(&s) == 0, "0-rx avg/min are 0 (no div-by-zero)");
    ping_stats_init(&s);
    check(ping_loss_pct(&s) == 0 && ping_avg_ms(&s) == 0, "empty stats are 0");

    /* formatting */
    ping_format_probe(line, sizeof line, "example.com:80", 2, 1, 7);
    check(strcmp(line, "64 bytes: seq=2 time=7 ms") == 0, "probe ok line");
    ping_format_probe(line, sizeof line, "93.184.216.34", 2, 1, 7);
    check(strcmp(line, "64 bytes: seq=2 time=7 ms") == 0, "probe line is address-free (in the header)");
    ping_format_probe(line, sizeof line, "example.com:80", 3, 0, 0);
    check(strcmp(line, "Request timeout for seq=3") == 0, "probe timeout line");

    ping_format_header(line, sizeof line, "example.com", "93.184.216.34");
    check(strcmp(line, "PING example.com (93.184.216.34)") == 0, "header shows the resolved IP");
    ping_format_header(line, sizeof line, "example.com", "example.com");
    check(strcmp(line, "PING example.com") == 0, "header omits a redundant IP");
    ping_format_header(line, sizeof line, "example.com", 0);
    check(strcmp(line, "PING example.com") == 0, "header without an IP");

    ping_stats_init(&s);
    ping_stats_record_ok(&s, 10);
    ping_stats_record_ok(&s, 20);
    ping_format_summary(line, sizeof line, &s);
    check(strstr(line, "2 packets transmitted, 2 received, 0% packet loss") != NULL &&
              strstr(line, "rtt min/avg/max = 10/15/20 ms") != NULL, "summary line");
    /* A2-709: the guest printer stopped after "2 packets transmitted, " with
     * the old six-specifier format, so the summary is now built from
     * single-specifier appends; pin the complete string and truncation. */
    check(strcmp(line, "2 packets transmitted, 2 received, 0% packet loss\n"
                       "rtt min/avg/max = 10/15/20 ms") == 0, "summary is complete");
    {
        char small[24];
        ping_format_summary(small, sizeof small, &s);
        check(strlen(small) == sizeof small - 1 && small[0] == '2',
              "summary truncates cleanly in a small buffer");
    }

    /* dotted-quad detection (mode routing only; netd re-validates) */
    check(ping_is_ipv4("10.77.0.1") == 1, "ipv4 dotted quad");
    check(ping_is_ipv4("0.0.0.0") == 1, "ipv4 zeros");
    check(ping_is_ipv4("255.255.255.255") == 1, "ipv4 broadcast");
    check(ping_is_ipv4("example.com") == 0, "ipv4 rejects names");
    check(ping_is_ipv4("10.77.0") == 0, "ipv4 rejects short");
    check(ping_is_ipv4("10.77.0.1.2") == 0, "ipv4 rejects long");
    check(ping_is_ipv4("10.77.0.256") == 0, "ipv4 rejects >255");
    check(ping_is_ipv4("") == 0, "ipv4 rejects empty");
    check(ping_is_ipv4("10.77.0.x") == 0, "ipv4 rejects letters");
    check(ping_is_ipv4(" 203.0.113.1") == 0, "ipv4 rejects leading space");

    /* ICMP echo-reply matching (tap-scan predicate) */
    {
        /* 40-byte echo reply, id 0x1234 seq 7, no options
         * (type, code, cksum, id-hi, id-lo, seq-hi, seq-lo, data...) */
        static const unsigned char good[40] = {
            0x45, 0, 0, 40, 0, 0, 0, 0, 64, 1, 0, 0,
            10, 77, 0, 2, 10, 77, 0, 1,
            0, 0, 0xAB, 0xCD, 0x12, 0x34, 0, 7, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0,
        };
        unsigned char pkt[40];
        memcpy(pkt, good, sizeof pkt);
        check(ping_icmp_match(pkt, 40, 0x1234, 7) == 1, "icmp reply with id/seq matches");
        check(ping_icmp_match(pkt, 40, 0x1235, 7) == 0, "icmp reply with wrong id rejected");
        check(ping_icmp_match(pkt, 40, 0x1234, 8) == 0, "icmp reply with wrong seq rejected");
        pkt[20] = 8;
        check(ping_icmp_match(pkt, 40, 0x1234, 7) == 0, "icmp echo request is not a reply");
        pkt[20] = 0;
        pkt[0] = 0x4F;
        check(ping_icmp_match(pkt, 40, 0x1234, 7) == 0, "icmp lying IHL rejected");
        pkt[0] = 0x45;
        check(ping_icmp_match(pkt, 20, 0x1234, 7) == 0, "icmp short packet rejected");
        check(ping_icmp_match(pkt, 0, 0x1234, 7) == 0, "icmp empty packet rejected");
    }

    /* mode selection: flags win, then an explicit serial request, then port
     * and names, then netd, then the chip (A2-1249). */
    check(ping_pick_mode(1, 1, 0, 1, 1, 1, 0) == PING_MODE_ERR_USAGE,
          "-I and -T together is a usage error");
    check(ping_pick_mode(1, 0, 0, 1, 0, 1, 0) == PING_MODE_ICMP,
          "-I forces ICMP without netd (the chip is no ICMP path)");
    check(ping_pick_mode(1, 0, 0, 1, 1, 1, 1) == PING_MODE_ERR_USAGE,
          "-S with -I is a usage error");
    check(ping_pick_mode(0, 1, 0, 1, 1, 1, 0) == PING_MODE_CHIP,
          "-T on a literal IPv4 uses the chip when one is present");
    check(ping_pick_mode(0, 1, 0, 1, 1, 0, 0) == PING_MODE_GATEWAY,
          "-T without a chip falls back to the gateway");
    check(ping_pick_mode(0, 0, 1, 1, 1, 1, 0) == PING_MODE_CHIP,
          "host:port on a literal IPv4 uses the chip");
    check(ping_pick_mode(0, 0, 1, 0, 1, 1, 0) == PING_MODE_GATEWAY,
          "names keep the gateway (the chip cannot resolve)");
    check(ping_pick_mode(0, 0, 0, 0, 1, 1, 0) == PING_MODE_GATEWAY,
          "bare names go to the gateway (resolves + ICMPs)");
    check(ping_pick_mode(0, 0, 0, 1, 1, 1, 0) == PING_MODE_ICMP,
          "bare IP + netd stays ICMP even with a chip");
    check(ping_pick_mode(0, 0, 0, 1, 0, 1, 0) == PING_MODE_ERR_CHIP_ICMP,
          "bare IP, no netd, chip present: refuse (the chip cannot ICMP)");
    check(ping_pick_mode(0, 0, 0, 1, 0, 0, 0) == PING_MODE_GATEWAY,
          "bare IP without netd and without a chip uses the gateway");
    check(ping_pick_mode(0, 0, 0, 1, 0, 1, 1) == PING_MODE_GATEWAY,
          "-S takes the serial gateway even with a chip");
    check(ping_pick_mode(0, 0, 1, 1, 1, 1, 1) == PING_MODE_GATEWAY,
          "-S overrides the chip for a port, too");

    /* the serial guard: one decision, three refusals */
    check(ping_serial_block(0, 0, 0) == PING_SERIAL_OK,
          "free line, no chip: the gateway runs");
    check(ping_serial_block(1, 0, 0) == PING_SERIAL_CHIP,
          "a chip present refuses the serial gateway");
    check(ping_serial_block(0, 1, 0) == PING_SERIAL_HELD,
          "a polled line (getty) refuses the serial gateway");
    check(ping_serial_block(1, 1, 0) == PING_SERIAL_HELD,
          "getty is named first (the live risk)");
    check(ping_serial_block(1, 1, 1) == PING_SERIAL_OK,
          "-S takes either block (explicit request)");

    /* every refusal is one clear line naming the way out */
    {
        char m[256];
        check(ping_format_refusal(m, sizeof m, PING_MODE_ERR_CHIP_ICMP, "192.0.2.1") > 0 &&
                  strstr(m, "192.0.2.1") && strstr(m, "-T") && strstr(m, "-S"),
              "the no-ICMP refusal names the target and both ways out");
        check(ping_format_refusal(m, sizeof m, PING_SERIAL_HELD, "h") > 0 &&
                  strstr(m, "getty") && strstr(m, "ttya0"),
              "the held-line refusal names getty and the console");
        check(ping_format_refusal(m, sizeof m, PING_SERIAL_CHIP, "192.0.2.1:80") > 0 &&
                  strstr(m, "192.0.2.1:80") && strstr(m, "-S"),
              "the chip refusal shows -S");
        check(ping_format_refusal(m, sizeof m, 77, "h") > 0 && strstr(m, "refused"),
              "an unknown reason still prints a line");
    }

    /* chip targets are a literal IPv4 and an explicit port */
    {
        unsigned char ip[4];
        unsigned port = 0;
        check(ping_parse_chip_target("192.0.2.1:80", ip, &port) == 0 &&
                  ip[0] == 10 && ip[1] == 42 && ip[2] == 0 && ip[3] == 1 && port == 80,
              "chip target ip:port");
        check(ping_parse_chip_target("192.0.2.1", ip, &port) != 0, "chip target needs a port");
        check(ping_parse_chip_target("192.0.2.1:0", ip, &port) != 0, "chip target port 0 rejected");
        check(ping_parse_chip_target("192.0.2.1:65536", ip, &port) != 0,
              "chip target port >65535 rejected");
        check(ping_parse_chip_target("10.42.0.299:80", ip, &port) != 0,
              "chip target bad octet rejected");
        check(ping_parse_chip_target("h:80", ip, &port) != 0, "chip target non-IP rejected");
        check(ping_parse_chip_target("192.0.2.1:80x", ip, &port) != 0,
              "chip target trailing junk rejected");
    }

    /* the host part decides the literal-IPv4 tests, not the port */
    check(ping_host_is_ipv4("203.0.113.5", 0), "bare IPv4 host");
    check(ping_host_is_ipv4("203.0.113.5:2323", 0), "IPv4:port host part");
    check(ping_host_is_ipv4("203.0.113.5", "2323"), "IPv4 + -p port");
    check(!ping_host_is_ipv4("example.com:80", 0), "name:port is not IPv4");
    check(!ping_host_is_ipv4("", 0), "empty host");

    if (fails)
        printf("ping-host-test: %d FAILURES\n", fails);
    else
        printf("ping-host-test: ALL PASS\n");
    return fails != 0;
}
