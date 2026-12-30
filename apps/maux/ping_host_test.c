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
    check(ping_is_ipv4("198.51.100.1") == 1, "ipv4 dotted quad");
    check(ping_is_ipv4("0.0.0.0") == 1, "ipv4 zeros");
    check(ping_is_ipv4("255.255.255.255") == 1, "ipv4 broadcast");
    check(ping_is_ipv4("example.com") == 0, "ipv4 rejects names");
    check(ping_is_ipv4("198.51.100") == 0, "ipv4 rejects short");
    check(ping_is_ipv4("198.51.100.1.2") == 0, "ipv4 rejects long");
    check(ping_is_ipv4("198.51.100.256") == 0, "ipv4 rejects >255");
    check(ping_is_ipv4("") == 0, "ipv4 rejects empty");
    check(ping_is_ipv4("198.51.100.x") == 0, "ipv4 rejects letters");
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
          "names with a port keep the gateway (TCP probe needs a port)");
    check(ping_pick_mode(0, 0, 0, 0, 1, 1, 0) == PING_MODE_CHIP_ICMP,
          "bare names use chip ICMP (chip DNS resolvers)");
    check(ping_pick_mode(0, 0, 0, 1, 1, 1, 0) == PING_MODE_CHIP_ICMP,
          "bare IP + chip uses chip ICMP even with netd");
    check(ping_pick_mode(0, 0, 0, 1, 0, 1, 0) == PING_MODE_CHIP_ICMP,
          "bare IP, no netd, chip present: chip ICMP (IPRAW)");
    check(ping_pick_mode(0, 0, 0, 0, 1, 0, 0) == PING_MODE_GATEWAY,
          "bare name without a chip goes to the gateway");
    check(ping_pick_mode(0, 1, 0, 0, 1, 1, 0) == PING_MODE_GATEWAY,
          "-T on a name stays a TCP probe, not ICMP");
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
                  ip[0] == 192 && ip[1] == 0 && ip[2] == 2 && ip[3] == 1 && port == 80,
              "chip target ip:port");
        check(ping_parse_chip_target("192.0.2.1", ip, &port) != 0, "chip target needs a port");
        check(ping_parse_chip_target("192.0.2.1:0", ip, &port) != 0, "chip target port 0 rejected");
        check(ping_parse_chip_target("192.0.2.1:65536", ip, &port) != 0,
              "chip target port >65535 rejected");
        check(ping_parse_chip_target("192.0.2.299:80", ip, &port) != 0,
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

    /* A2-1613: RFC 1071 checksum (even/odd lengths, carry fold, all-zero) */
    {
        static const unsigned char even4[] = {0x00, 0x01, 0xF2, 0x03};
        static const unsigned char odd3[] = {0x00, 0x01, 0xF2};
        static const unsigned char carry[] = {0xFF, 0xFF, 0xFF, 0xFF};
        static const unsigned char zeros[] = {0, 0, 0, 0};
        /* RFC 1071 section 3 example: 00 01 f2 03 f4 f5 f6 f7 -> 0x220D */
        static const unsigned char rfc[] = {0x00, 0x01, 0xF2, 0x03,
                                            0xF4, 0xF5, 0xF6, 0xF7};
        check(ping_icmp_checksum(even4, 4) == 0x0DFB, "checksum even length");
        check(ping_icmp_checksum(odd3, 3) == 0x0DFE, "checksum odd length pads high byte");
        check(ping_icmp_checksum(carry, 4) == 0x0000, "checksum carry folds to 0xFFFF -> 0");
        check(ping_icmp_checksum(zeros, 4) == 0xFFFF, "checksum of zeros is 0xFFFF");
        check(ping_icmp_checksum(rfc, 8) == 0x220D, "checksum RFC 1071 example");
        check(ping_icmp_checksum(rfc, 0) == 0xFFFF, "checksum empty is 0xFFFF");
        check(ping_icmp_checksum(0, 4) == 0, "checksum null buffer rejected");
    }

    /* Echo Request construction + Echo Reply matching/filtering */
    {
        unsigned char msg[64], pkt[128], bad[128];
        static const unsigned char payload[4] = {1, 2, 3, 4};
        int n = ping_icmp_build(msg, sizeof msg, 0x1234, 7, payload, 4);
        int pn;

        check(n == 12, "echo request length is 8+payload");
        check(msg[0] == 8 && msg[1] == 0 && msg[4] == 0x12 && msg[5] == 0x34 &&
                  msg[6] == 0 && msg[7] == 7 && msg[8] == 1 && msg[11] == 4,
              "echo request type/code/id/seq/payload");
        check(ping_icmp_checksum(msg, n) == 0, "echo request checksum validates");
        check(ping_icmp_build(msg, 8, 1, 1, payload, 4) == -1, "build rejects small buffer");
        check(ping_icmp_build(msg, sizeof msg, 1, 1, 0, 4) == -1, "build rejects null payload");
        check(ping_icmp_build(msg, sizeof msg, 1, 1, 0, 0) == 8, "build with no payload");

        /* Turn the request into a reply inside a full IPv4 datagram. */
        memset(pkt, 0, sizeof pkt);
        pkt[0] = 0x45; pkt[9] = 1;
        pkt[16] = 10; pkt[17] = 42; pkt[18] = 0; pkt[19] = 1;
        pkt[20] = 10; pkt[21] = 42; pkt[22] = 0; pkt[23] = 2;
        memcpy(pkt + 20, msg, (unsigned)n);
        pkt[20] = 0; pkt[22] = 0; pkt[23] = 0;
        pn = ping_icmp_build(pkt + 20, sizeof pkt - 20, 0x1234, 7, payload, 4);
        pkt[20] = 0; pkt[22] = 0; pkt[23] = 0;
        {
            unsigned c = ping_icmp_checksum(pkt + 20, pn);
            pkt[22] = (unsigned char)(c >> 8);
            pkt[23] = (unsigned char)c;
        }
        check(ping_icmp_reply_valid(pkt, 20 + pn, 0x1234, 7) == 1,
              "ipraw reply with id/seq + valid checksum matches");
        check(ping_icmp_reply_valid(pkt, 20 + pn, 0x1235, 7) == 0, "reply wrong id rejected");
        check(ping_icmp_reply_valid(pkt, 20 + pn, 0x1234, 8) == 0, "reply wrong seq rejected");
        check(ping_icmp_match_msg(pkt + 20, pn, 0x1234, 7) == 1, "bare reply msg matches");
        memcpy(bad, pkt, sizeof bad);
        bad[22] ^= 0xFF;
        check(ping_icmp_reply_valid(bad, 20 + pn, 0x1234, 7) == 0, "reply bad checksum rejected");
        memcpy(bad, pkt, sizeof bad);
        bad[20] = 8; bad[22] = 0; bad[23] = 0;
        {
            unsigned c = ping_icmp_checksum(bad + 20, pn);
            bad[22] = (unsigned char)(c >> 8);
            bad[23] = (unsigned char)c;
        }
        check(ping_icmp_reply_valid(bad, 20 + pn, 0x1234, 7) == 0, "echo request is not a reply");
        memcpy(bad, pkt, sizeof bad);
        bad[21] = 3; bad[22] = 0; bad[23] = 0;
        {
            unsigned c = ping_icmp_checksum(bad + 20, pn);
            bad[22] = (unsigned char)(c >> 8);
            bad[23] = (unsigned char)c;
        }
        check(ping_icmp_reply_valid(bad, 20 + pn, 0x1234, 7) == 0, "reply nonzero code rejected");
        check(ping_icmp_reply_valid(pkt, 20, 0x1234, 7) == 0, "truncated packet rejected");
        check(ping_icmp_reply_valid(pkt, 7, 0x1234, 7) == 0, "tiny packet rejected");
        check(ping_icmp_match_msg(pkt + 20, 4, 0x1234, 7) == 0, "truncated msg rejected");
        memcpy(bad, pkt, sizeof bad);
        bad[9] = 6;
        check(ping_icmp_reply_valid(bad, 20 + pn, 0x1234, 7) == 0, "non-ICMP protocol rejected");
        /* odd-length reply (payload 5) still validates end to end */
        pn = ping_icmp_build(pkt + 20, sizeof pkt - 20, 0xABCD, 9,
                             (const unsigned char *)"\x01\x02\x03\x04\x05", 5);
        pkt[20] = 0;
        {
            unsigned c;
            pkt[22] = 0; pkt[23] = 0;
            c = ping_icmp_checksum(pkt + 20, pn);
            pkt[22] = (unsigned char)(c >> 8);
            pkt[23] = (unsigned char)c;
        }
        check(pn == 13 && ping_icmp_reply_valid(pkt, 20 + pn, 0xABCD, 9) == 1,
              "odd-length reply matches");
        /* A2-1636: KSOCK_IPRAW reads deliver the bare ICMP message (the
         * driver strips the W5100 [IP(4)][len(2)] RX header). */
        check(ping_icmp_rx_valid(pkt + 20, pn, 0xABCD, 9) == 1, "rx: bare ICMP reply matches");
        check(ping_icmp_rx_valid(pkt, 20 + pn, 0xABCD, 9) == 1, "rx: IPv4-framed reply still matches");
        check(ping_icmp_rx_valid(pkt + 20, pn, 0xABCD, 10) == 0, "rx: wrong seq rejected");
        check(ping_icmp_rx_valid(pkt + 20, 7, 0xABCD, 9) == 0, "rx: short message rejected");
        {
            /* an un-stripped W5100 header in front must not match */
            unsigned char raw[64];
            raw[0] = 10; raw[1] = 42; raw[2] = 0; raw[3] = 1;
            raw[4] = 0; raw[5] = (unsigned char)pn;
            memcpy(raw + 6, pkt + 20, (size_t)pn);
            check(ping_icmp_rx_valid(raw, 6 + pn, 0xABCD, 9) == 0,
                  "rx: leftover 6-byte IPRAW header rejected");
            check(ping_icmp_rx_valid(raw + 6, raw[5], 0xABCD, 9) == 1,
                  "rx: payload framed by the header length matches");
        }
    }

    /* help: -h / --help exit 0 (ping_is_help is the parser's gate) */
    check(ping_is_help("-h") == 1, "-h is help");
    check(ping_is_help("--help") == 1, "--help is help");
    check(ping_is_help("-H") == 0, "-H is not help");
    check(ping_is_help("--hel") == 0, "--hel is not help");
    check(ping_is_help("host") == 0, "a host is not help");
    check(ping_pick_mode(0, 1, 1, 1, 0, 1, 0) == PING_MODE_CHIP,
          "-T host:port on chip IPv4 stays the TCP probe");

    if (fails)
        printf("ping-host-test: %d FAILURES\n", fails);
    else
        printf("ping-host-test: ALL PASS\n");
    return fails != 0;
}
