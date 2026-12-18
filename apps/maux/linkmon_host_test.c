/* linkmon_host_test.c -- host unit tests for the A2-677 linkmon core.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I sdk/maux/include -I apps/maux \
 *       apps/maux/linkmon_host_test.c -o build/linkmon_host_test
 *
 * Covers the netd.stat/netd.conf parsers, the rate and VJHC-ratio arithmetic
 * (zero division, counter wrap, saturation) and the exact five-line dashboard
 * text, including the all-zero/DOWN case.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "linkmon_core.h"
#include "host_tmpdir.h"           /* A2-1698 */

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

/* Render to a temp fd and read the text back. */
static int render_to(char *buf, int cap, const lm_conf *c, const lm_stat *s,
                     const lm_rates *r, const lm_serial *ser, int up,
                     unsigned long uptime)
{
    char tmpl[512];
    int fd;
    snprintf(tmpl, sizeof tmpl, "%s/linkmonXXXXXX", host_tmpdir());
    fd = mkstemp(tmpl);
    int n;

    if (fd < 0)
        return -1;
    unlink(tmpl);
    if (lm_render(fd, c, s, r, ser, up, uptime) != 0) {
        close(fd);
        return -1;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        close(fd);
        return -1;
    }
    n = (int)read(fd, buf, (size_t)(cap - 1));
    close(fd);
    if (n < 0)
        n = 0;
    buf[n] = '\0';
    return n;
}

static void test_stat_parse(void)
{
    const char *text =
        "rx_packets 12\ntx_packets 5\nrx_bytes 1234\ntx_bytes 567\n"
        "crc_errors 3\noversize 2\nvj_compressed 12\nvj_uncompressed 20\n"
        "future_key 99\n";
    lm_stat s;

    memset(&s, 0, sizeof s);
    check(lm_stat_parse(text, (int)strlen(text), &s) == 8,
          "stat: eight known keys are set");
    check(s.rx_packets == 12 && s.tx_packets == 5 &&
          s.rx_bytes == 1234 && s.tx_bytes == 567,
          "stat: packet and byte counters parse");
    check(s.crc_errors == 3 && s.oversize == 2 &&
          s.vj_compressed == 12 && s.vj_uncompressed == 20,
          "stat: error and VJHC counters parse");

    /* a malformed value leaves the field alone */
    {
        const char *bad = "rx_bytes notanumber\n";
        lm_stat t;
        memset(&t, 0, sizeof t);
        t.rx_bytes = 7;
        check(lm_stat_parse(bad, (int)strlen(bad), &t) == 0 && t.rx_bytes == 7,
              "stat: a malformed value is ignored");
    }
}

static void test_conf_parse(void)
{
    const char *text = "ip 10.77.0.2\nmask 255.255.255.0\ngw 10.77.0.1\ndns 10.77.0.1\nmtu 296\n";
    lm_conf c;

    memset(&c, 0, sizeof c);
    check(lm_conf_parse(text, (int)strlen(text), &c) == 5, "conf: five keys are set");
    check(c.ip == 0x0A4D0002u && c.gw == 0x0A4D0001u && c.dns == 0x0A4D0001u,
          "conf: addresses parse");
    check(c.mask == 0xFFFFFF00u, "conf: the netmask parses");
    check(c.mtu == 296, "conf: the MTU parses");

    {
        const char *bad = "ip 999.1.1.1\nmtu 0\n";
        lm_conf d;
        memset(&d, 0, sizeof d);
        d.ip = 0x01020304u;
        d.mtu = 576;
        check(lm_conf_parse(bad, (int)strlen(bad), &d) == 0 &&
              d.ip == 0x01020304u && d.mtu == 576,
              "conf: a bad address and a zero MTU are ignored");
    }
}

static void test_math(void)
{
    check(lm_rate(2000, 1000, 1000, 1000) == 1000, "math: 1000 bytes in 1 s is 1000 B/s");
    check(lm_rate(1500, 1000, 500, 1000) == 1000, "math: 500 bytes in 500 ms is 1000 B/s");
    check(lm_rate(1000, 1000, 0, 1000) == 0, "math: dt_ms 0 has no rate");
    check(lm_rate(10, 0xFFFFFFF0u, 1000, 1000) == 26,
          "math: a 32-bit counter wrap is modular (26)");
    check(lm_rate(0xFFFFFFF0u, 0, 1, 1000) == LM_U32MAX,
          "math: an overflowing multiply saturates");

    check(lm_vj_ratio_pct(0, 0) == 0, "ratio: no TCP traffic is 0%");
    check(lm_vj_ratio_pct(12, 20) == 37, "ratio: 12 of 32 is 37%");
    check(lm_vj_ratio_pct(5, 0) == 100, "ratio: all compressed is 100%");
    check(lm_vj_ratio_pct(LM_U32MAX, 1) == 0, "ratio: wrapped counters are 0%");
}

static void test_render(void)
{
    lm_conf c;
    lm_stat s;
    lm_rates r;
    lm_serial ser;
    char buf[512];

    c.ip = 0x0A4D0002u; c.mask = 0xFFFFFF00u; c.gw = 0x0A4D0001u;
    c.dns = 0x0A4D0001u; c.mtu = 576;
    memset(&s, 0, sizeof s);
    s.rx_bytes = 1234; s.tx_bytes = 567; s.rx_packets = 12; s.tx_packets = 5;
    s.vj_compressed = 12; s.vj_uncompressed = 20;
    memset(&r, 0, sizeof r);
    r.rx_bps = 1234; r.tx_bps = 567; r.rx_pps = 12; r.tx_pps = 5; r.vj_ratio_pct = 37;
    r.valid = 1;
    ser.irqs = 4321; ser.overruns = 0; ser.drops = 0;

    check(render_to(buf, (int)sizeof buf, &c, &s, &r, &ser, 1, 3600) > 0,
          "render: the UP dashboard writes");
    check(strcmp(buf,
        "== Wozix link ==  UP  up 3600 s\n"
        "ip 10.77.0.2  mtu 576  gw 10.77.0.1  dns 10.77.0.1\n"
        "rx 1234 B/s  12 pkt/s   tx 567 B/s  5 pkt/s\n"
        "vjhc 37% (12/32)  crc 0  oversize 0\n"
        "6551 irq 4321  overrun 0  drop 0\n") == 0,
        "render: the UP dashboard matches exactly");

    memset(&c, 0, sizeof c);
    memset(&s, 0, sizeof s);
    memset(&r, 0, sizeof r);
    memset(&ser, 0, sizeof ser);
    check(render_to(buf, (int)sizeof buf, &c, &s, &r, &ser, 0, 0) > 0,
          "render: the DOWN dashboard writes");
    check(strcmp(buf,
        "== Wozix link ==  DOWN  up 0 s\n"
        "ip 0.0.0.0  mtu 0  gw 0.0.0.0  dns 0.0.0.0\n"
        "rx 0 B/s  0 pkt/s   tx 0 B/s  0 pkt/s\n"
        "vjhc 0% (0/0)  crc 0  oversize 0\n"
        "6551 irq 0  overrun 0  drop 0\n") == 0,
        "render: the DOWN dashboard matches exactly");
}

int main(void)
{
    test_stat_parse();
    test_conf_parse();
    test_math();
    test_render();
    printf("linkmon_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
