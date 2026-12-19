/* tinyfmt_host_test.c -- host tests for the A2-672 tinyfmt helpers.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I sdk/maux/include \
 *       apps/maux/tinyfmt_host_test.c
 *
 * The helpers call write(2) straight through, so the test supplies its own
 * write() into a capture buffer: that is the whole transport, and it lets every
 * helper be checked byte for byte, including the failure path. Because the
 * buffer then owns the output, the verdict is the exit code (0 = every check
 * passed) and the runner prints the summary; a failing check's text goes into
 * the capture buffer.
 */

#include "tinyfmt.h"

static char out[256];
static unsigned out_len;
static int fail_at;                     /* return -1 from the Nth write (0 = never) */
static unsigned calls;

int write(int fd, const void *buf, unsigned count)
{
    (void)fd;
    if (fail_at && ++calls >= (unsigned)fail_at)
        return -1;
    ++calls;
    if (out_len + count >= sizeof out)
        return -1;
    {
        const unsigned char *b = (const unsigned char *)buf;
        unsigned i;
        for (i = 0; i < count; i++)
            out[out_len + i] = (char)b[i];
    }
    out_len += count;
    return (int)count;
}

static int checks, fails;

static void check(int cond, const char *what)
{
    if (!cond) {
        ++fails;
        tf_puts(1, "FAIL: ");
        tf_puts(1, what);
        tf_nl(1);
    }
    ++checks;
}

static void reset(void)
{
    out_len = 0;
    out[0] = '\0';
    fail_at = 0;
    calls = 0;
}

/* No <string.h>/<stdio.h>: the SDK's sys/types.h owns size_t, so the test uses
 * only what the header under test may use. expect() compares byte by byte and
 * the summary is printed with the helper being tested. */
static int eq(const char *want)
{
    unsigned i = 0;

    while (want[i]) {
        if (i >= out_len || out[i] != want[i])
            return 0;
        i++;
    }
    return i == out_len;
}

int main(void)
{
    reset();
    check(tf_puts(1, "hi") == 0 && eq("hi"), "tf_puts writes the string");
    check(tf_putc(1, '!') == 0 && eq("hi!"), "tf_putc writes one byte");
    check(tf_nl(1) == 0 && eq("hi!\n"), "tf_nl writes a newline");

    reset();
    check(tf_u32(1, 0) == 0 && eq("0"), "tf_u32 prints zero");
    reset();
    check(tf_u32(1, 7) == 0 && eq("7"), "tf_u32 prints a digit");
    reset();
    check(tf_u32(1, 12345) == 0 && eq("12345"), "tf_u32 prints several digits");
    reset();
    check(tf_u32(1, 4294967295UL) == 0 && eq("4294967295"), "tf_u32 prints a 32-bit maximum");
    reset();
    check(tf_u32(1, 1000) == 0 && eq("1000"), "tf_u32 keeps trailing zeros");

    reset();
    check(tf_i32(1, 42) == 0 && eq("42"), "tf_i32 prints a positive value");
    reset();
    check(tf_i32(1, -7) == 0 && eq("-7"), "tf_i32 prints a negative value");
    reset();
    check(tf_i32(1, 0) == 0 && eq("0"), "tf_i32 prints zero without a sign");

    reset();
    check(tf_hex8(1, 0xAB) == 0 && eq("ab"), "tf_hex8 is lowercase");
    reset();
    check(tf_hex8(1, 0x05) == 0 && eq("05"), "tf_hex8 pads to two digits");
    reset();
    check(tf_hex16(1, 0x12AB) == 0 && eq("12ab"), "tf_hex16 is four digits");
    reset();
    check(tf_hex16(1, 0x00FF) == 0 && eq("00ff"), "tf_hex16 pads to four digits");

    reset();
    check(tf_hex8u(1, 0xAB) == 0 && eq("AB"), "tf_hex8u is uppercase");
    reset();
    check(tf_hex8u(1, 0x05) == 0 && eq("05"), "tf_hex8u pads to two digits");

    reset();
    check(tf_ip4(1, 198, 51, 100, 2) == 0 && eq("198.51.100.2"), "tf_ip4 prints a dotted quad");
    reset();
    check(tf_ip4(1, 0, 0, 0, 0) == 0 && eq("0.0.0.0"), "tf_ip4 prints all zeros");
    reset();
    check(tf_ip4(1, 203, 0, 113, 250) == 0 && eq("203.0.113.250"), "tf_ip4 prints a /24 address");

    reset();
    check(tf_pad(1, "ab", 5) == 0 && eq("ab   "), "tf_pad pads a short field");
    reset();
    check(tf_pad(1, "abcdef", 3) == 0 && eq("abcdef"), "tf_pad never truncates");
    reset();
    check(tf_pad(1, "", 2) == 0 && eq("  "), "tf_pad pads an empty field");
    reset();
    check(tf_pad(1, 0, 2) == -1, "tf_pad rejects a null string");

    /* a failed write is reported, not ignored */
    reset();
    fail_at = 1;
    check(tf_puts(1, "abc") == -1, "tf_puts reports a failed write");
    reset();
    fail_at = 1;
    check(tf_putc(1, 'x') == -1, "tf_putc reports a failed write");
    reset();
    check(tf_puts(1, "") == 0 && out_len == 0, "tf_puts of an empty string writes nothing");
    reset();
    check(tf_puts(1, 0) == -1, "tf_puts rejects a null string");
    reset();
    check(tf_write(1, "x", 0) == 0 && out_len == 0, "tf_write of zero bytes writes nothing");

    tf_puts(1, "tinyfmt: ");
    tf_u32(1, (unsigned long)checks);
    tf_puts(1, " checks, ");
    tf_u32(1, (unsigned long)fails);
    tf_puts(1, " failures\n");
    return fails ? 1 : 0;
}
