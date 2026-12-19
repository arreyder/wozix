/* cogsbench host unit test (A2-1362).
 *
 * Drives the exact core the guest builds (cogsbench_core.h):
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I apps/maux \
 *       apps/maux/cogsbench_host_test.c -o build/cogsbench_host_test
 *
 * Covers CLI parsing, frame framing, the TCP_PING reply decoder, the
 * min/avg/max aggregator, the tick/KB-s math (including the zero-tick
 * division guard and the 16-/32-bit overflow clamps) and the KEY=VALUE
 * formatter.  Exit 0 iff every check passes.
 */
#include <stdio.h>
#include <string.h>
#include "cogsbench_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        ++fails;
        printf("FAIL: %s\n", what);
    }
}

static void test_parse(void)
{
    struct cb_args a;
    char *ping[] = { "ping", "-n", "7" };
    char *fifo[] = { "fifo", "-b", "1024", "-n", "3" };
    char *tcp[] = { "tcpping", "10.42.0.1", "6504", "-n", "5" };
    char *str[] = { "stream", "10.42.0.1", "6504", "-b", "4096", "-r" };
    char *all[] = { "all", "10.42.0.1", "6504" };
    char *bad1[] = { "ping", "-n", "0" };
    char *bad2[] = { "stream", "host" };              /* missing port */
    char *bad3[] = { "stream", "host", "70000" };     /* port range */
    char *bad4[] = { "ping", "-x" };
    char *bad5[] = { "tcpping", "h", "80", "-b", "10" };
    char *bad6[] = { "all", "h", "80", "-n", "2" };
    char *bad7[] = { "nope" };

    cb_parse(3, ping, &a);
    check(a.ok && a.cmd == CB_CMD_PING && a.count == 7, "ping -n 7 parses");

    cb_parse(5, fifo, &a);
    check(a.ok && a.cmd == CB_CMD_FIFO && a.count == 3 && a.bytes == 1024,
          "fifo -b 1024 -n 3 parses");

    cb_parse(5, tcp, &a);
    check(a.ok && a.cmd == CB_CMD_TCPPING && !strcmp(a.host, "10.42.0.1") &&
          a.port == 6504 && a.count == 5, "tcpping host port -n parses");

    cb_parse(6, str, &a);
    check(a.ok && a.cmd == CB_CMD_STREAM && a.bytes == 4096 && a.recv == 1,
          "stream -b 4096 -r parses");

    cb_parse(3, all, &a);
    check(a.ok && a.cmd == CB_CMD_ALL && a.port == 6504, "all host port parses");

    /* defaults */
    { char *d[] = { "ping" }; cb_parse(1, d, &a);
      check(a.ok && a.count == CB_DEF_PING_N, "ping defaults to 4 probes"); }
    { char *d[] = { "fifo" }; cb_parse(1, d, &a);
      check(a.ok && a.count == CB_DEF_FIFO_N && a.bytes == CB_DEF_FIFO_B,
            "fifo defaults to 1 call / 256 bytes"); }
    { char *d[] = { "stream", "h", "80" }; cb_parse(3, d, &a);
      check(a.ok && a.bytes == CB_DEF_STREAM_B, "stream defaults to 64 KiB"); }

    cb_parse(3, bad1, &a); check(!a.ok, "ping -n 0 is rejected");
    cb_parse(2, bad2, &a); check(!a.ok, "stream without a port is rejected");
    cb_parse(3, bad3, &a); check(!a.ok, "port 70000 is rejected");
    cb_parse(2, bad4, &a); check(!a.ok, "unknown flag is rejected");
    cb_parse(5, bad5, &a); check(!a.ok, "tcpping -b is rejected");
    cb_parse(5, bad6, &a); check(!a.ok, "all with -n is rejected");
    cb_parse(1, bad7, &a); check(!a.ok, "unknown command is rejected");
}

static void test_framing(void)
{
    unsigned char h[3];
    unsigned char op;
    unsigned len;

    cb_frame_header(h, CB_OP_HASH, 0x0102);
    check(h[0] == 0x30 && h[1] == 0x02 && h[2] == 0x01, "header is op, lo, hi");
    cb_frame_parse(h, &op, &len);
    check(op == CB_OP_HASH && len == 0x0102, "16-bit length round trips");

    cb_frame_header(h, CB_OP_PING, 0);
    check(h[1] == 0 && h[2] == 0, "zero-length header");
    cb_frame_header(h, CB_OP_TCP_PING, 2048);
    cb_frame_parse(h, &op, &len);
    check(op == CB_OP_TCP_PING && len == 2048, "max payload length round trips");
    check(CB_REPLY(CB_OP_HASH) == 0xB0 && CB_REPLY(CB_OP_RANDOM) == 0xB1 &&
          CB_REPLY(CB_OP_TCP_PING) == 0x8C, "reply opcodes set bit 7");
}

static void test_tcpping(void)
{
    struct cb_tcpping t;
    unsigned char good[7] = { 0, 0x34, 0x12, 10, 42, 0, 1 };
    unsigned char shorty[6] = { 0, 0, 0, 0, 0, 0 };
    check(cb_tcpping_decode(good, 7, &t), "TCP_PING reply decodes");
    check(t.result == 0 && t.rtt_ms == 0x1234 && t.ip[0] == 10 && t.ip[3] == 1,
          "TCP_PING fields little-endian");
    check(!cb_tcpping_decode(shorty, 6, &t), "short TCP_PING reply is refused");
}

static void test_stats(void)
{
    struct cb_stats s;
    cb_stats_init(&s);
    check(cb_stats_avg(&s) == 0, "empty average is 0");
    cb_stats_add(&s, 5);
    cb_stats_add(&s, 1);
    cb_stats_add(&s, 9);
    check(s.n == 3 && s.min == 1 && s.max == 9 && cb_stats_avg(&s) == 5,
          "min/avg/max aggregate");
    cb_stats_add(&s, 65535);
    check(s.max == 65535 && cb_stats_avg(&s) == (5 + 1 + 9 + 65535) / 4,
          "large sample updates max and sum");
}

static void test_math(void)
{
    /* ticks -> ms at 60 Hz */
    check(cb_ticks_to_ms(60) == 1000, "60 ticks is 1000 ms");
    check(cb_ticks_to_ms(1) == 16, "one tick floors to 16 ms");

    /* zero-tick guard: no division, no runaway */
    check(cb_kbps(0, 0) == 0 && cb_kbps(100000, 0) == 0,
          "zero ticks yields 0 KiB/s, never a divide");

    /* 1 MiB over 60 ticks (1 s) is 1024 KiB/s */
    check(cb_kbps(1024UL * 1024UL, 60) == 1024, "1 MiB in 1 s is 1024 KiB/s");
    check(cb_kbps(65536UL, 60) == 64, "64 KiB in 1 s is 64 KiB/s");

    /* overflow clamps: huge byte/ tick inputs must not wrap to a small rate
     * or a negative-looking value.  bytes is clamped to 16 MiB, ticks to
     * ~1M, so bytes*60 and ticks*1024 stay inside a 32-bit unsigned long. */
    check(cb_kbps(0xFFFFFFFFUL, 0xFFFFFFFFUL) <=
          (CB_MAX_BYTES * 60UL) / (CB_MAX_TICKS * 1024UL),
          "extreme inputs stay within the clamped bound");
    check(cb_kbps(0xFFFFFFFFUL, 1) == (CB_MAX_BYTES * 60UL) / 1024UL,
          "byte clamp bounds an absurd rate");
}

static void test_format(void)
{
    char b[64];
    unsigned off = 0;

    check(cb_utoa(0, b, sizeof b) == 1 && !strcmp(b, "0"), "utoa 0");
    check(cb_utoa(65535, b, sizeof b) == 5 && !strcmp(b, "65535"), "utoa 65535 (16-bit)");
    check(cb_utoa(4294967295UL, b, sizeof b) == 10 && !strcmp(b, "4294967295"),
          "utoa 4294967295 (32-bit)");
    check(cb_utoa(123, b, 3) == 2 && !strcmp(b, "12"), "utoa truncates to cap");

    off = 0;
    check(cb_kv(b, sizeof b, &off, "PING_OK", 4) && !strcmp(b, "PING_OK=4\n"),
          "cb_kv emits KEY=value newline");
    check(cb_kvs(b, sizeof b, &off, "STATUS_LINK", "up") &&
          !strcmp(b, "PING_OK=4\nSTATUS_LINK=up\n"), "cb_kvs appends");
    off = sizeof b - 2;
    check(!cb_kv(b, sizeof b, &off, "TOO_LONG", 1), "cb_kv refuses to overflow");
}

int main(void)
{
    test_parse();
    test_framing();
    test_tcpping();
    test_stats();
    test_math();
    test_format();
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
