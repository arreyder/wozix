/* crtidle host unit test (A2-1494).
 *
 * Drives the exact core the guest builds (crtidle_core.h):
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I apps/maux \
 *       apps/maux/crtidle_host_test.c -o build/crtidle_host_test
 *
 * Covers CRTBLANK_TIMEOUT parsing (default 300, 0 disables, invalid
 * falls back to the default, huge values clamp), the /etc/rc.conf
 * byte scanner (line-start key only, first assignment wins, CR and
 * high-bit guest text, EOF-terminated value), the local-console gate
 * (console device bytes $80-$83 only; serial $85 and PTY $86-$8D are
 * bypassed, as are pipes/files/sockets), and the idle deadline
 * (expiry, poll budget, tick wrap, disabled-is-never-due), the $C01A
 * graphics-mode bit-7 guard (floating bus ignored), and the inhibit-file
 * PID parser (A2-4135).  Exit 0 iff every check passes.
 */
#include <stdio.h>
#include <string.h>

#include "crtidle_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("  ok   %s\n", what);
    } else {
        printf("  FAIL %s\n", what);
        ++fails;
    }
}

static void test_parse(void)
{
    unsigned long v = 999;

    check(ci_parse_timeout(NULL, &v) == 0 && v == 300, "NULL -> default 300");
    check(ci_parse_timeout("", &v) == 0 && v == 300, "empty -> default 300");
    check(ci_parse_timeout("0", &v) == 1 && v == 0, "0 disables");
    check(ci_parse_timeout("2", &v) == 1 && v == 2, "2 (sim override)");
    check(ci_parse_timeout("300", &v) == 1 && v == 300, "300");
    check(ci_parse_timeout("0007", &v) == 1 && v == 7, "leading zeros");
    check(ci_parse_timeout("86400", &v) == 1 && v == 86400, "one day");
    check(ci_parse_timeout("86401", &v) == 1 && v == 86400, "over a day clamps");
    check(ci_parse_timeout("99999999999999999999", &v) == 1 && v == 86400,
          "huge value clamps, no overflow");
    check(ci_parse_timeout("-5", &v) == 0 && v == 300, "negative -> default");
    check(ci_parse_timeout("abc", &v) == 0 && v == 300, "junk -> default");
    check(ci_parse_timeout("12x", &v) == 0 && v == 300, "trailing junk -> default");
    check(ci_parse_timeout(" 5", &v) == 0 && v == 300, "leading space -> default");
    check(ci_parse_timeout("+5", &v) == 0 && v == 300, "plus sign -> default");
}

static int scan(const char *text, unsigned long *out)
{
    struct ci_scan s;
    const unsigned char *p = (const unsigned char *)text;

    ci_scan_init(&s);
    while (*p)
        ci_scan_feed(&s, (char)*p++);
    ci_scan_finish(&s);
    return ci_scan_timeout(&s, out);
}

static void test_scan(void)
{
    unsigned long v = 0;
    int found;

    found = scan("VIDMODE=80\nCRTBLANK_TIMEOUT=300\nENABLE_DMESG=YES\n", &v);
    check(found && v == 300, "rc.conf: finds 300");
    found = scan("CRTBLANK_TIMEOUT=2\n", &v);
    check(found && v == 2, "rc.conf: finds sim override 2");
    found = scan("CRTBLANK_TIMEOUT=0\n", &v);
    check(found && v == 0, "rc.conf: 0 disables");
    found = scan("VIDMODE=80\nENABLE_DMESG=YES\n", &v);
    check(!found && v == 300, "rc.conf: missing key -> default");
    found = scan("# CRTBLANK_TIMEOUT=9\nCRTBLANK_TIMEOUT=42\n", &v);
    check(found && v == 42, "rc.conf: comment line does not match");
    found = scan("XCRTBLANK_TIMEOUT=9\n", &v);
    check(!found && v == 300, "rc.conf: prefixed key does not match");
    found = scan("CRTBLANK_TIMEOUT=42\nCRTBLANK_TIMEOUT=9\n", &v);
    check(found && v == 42, "rc.conf: first assignment wins");
    found = scan("CRTBLANK_TIMEOUT=abc\n", &v);
    check(!found && v == 300, "rc.conf: invalid value -> default");
    found = scan("CRTBLANK_TIMEOUT=\n", &v);
    check(!found && v == 300, "rc.conf: empty value -> default");
    found = scan("CRTBLANK_TIMEOUT=99999\n", &v);
    check(found && v == 86400, "rc.conf: huge value clamps");
    found = scan("A=1\nCRTBLANK_TIMEOUT=17", &v);
    check(found && v == 17, "rc.conf: EOF-terminated value counts");
    found = scan("CRTBLANK_TIMEOUT=5 # seconds\n", &v);
    check(found && v == 5, "rc.conf: inline comment ends the value");
    {
        /* Raw maux text: high bit set, CR line endings. */
        char raw[64];
        const char *plain = "VIDMODE=80\rCRTBLANK_TIMEOUT=23\r";
        unsigned i;
        for (i = 0; plain[i]; ++i)
            raw[i] = (char)((unsigned char)plain[i] | 0x80);
        raw[i] = 0;
        found = scan(raw, &v);
        check(found && v == 23, "rc.conf: high-bit CR text still scans");
    }
}

static void test_kind(void)
{
    check(ci_is_local_console(0x80) && ci_is_local_console(0x81) &&
          ci_is_local_console(0x82) && ci_is_local_console(0x83),
          "console device bytes $80-$83 are local");
    check(!ci_is_local_console(0x84), "$84 /dev/null is not local");
    check(!ci_is_local_console(0x85), "$85 SSC serial is not local");
    check(!ci_is_local_console(0x86) && !ci_is_local_console(0x89) &&
          !ci_is_local_console(0x8A) && !ci_is_local_console(0x8D),
          "PTY master/slave bytes are not local");
    check(!ci_is_local_console(1) && !ci_is_local_console(2) &&
          !ci_is_local_console(3) && !ci_is_local_console(6) &&
          !ci_is_local_console(-1) && !ci_is_local_console(0),
          "pipe/file/socket/closed are not local");
}

static void test_deadline(void)
{
    unsigned long base = 100000UL;   /* ticks */

    check(!ci_expired(300, base, base), "not due at the prompt");
    check(!ci_expired(300, base, base + 300UL * 60UL - 1UL), "not due 1 tick early");
    check(ci_expired(300, base, base + 300UL * 60UL), "due exactly at deadline");
    check(ci_expired(2, base, base + 120UL), "due after 2 s");
    check(!ci_expired(0, base, base + 86400UL * 60UL * 4UL), "0 never due");
    check(ci_poll_ms(300, base, base + 300UL * 60UL) == 0, "poll budget 0 when due");
    check(ci_poll_ms(0, base, base) == -1, "disabled: no poll budget");
    /* Tick wrap: activity just before the 32-bit wrap, now just after. */
    check(ci_deadline(2, base) == base + 120UL, "absolute deadline");
    check(ci_deadline(300, 0xFFFFFFF0UL) == ((0xFFFFFFF0UL + 18000UL) & 0xFFFFFFFFUL),
          "absolute deadline wraps masked to 32 bits");
    check(ci_expired(2, 0xFFFFFFF0UL, 200UL), "deadline survives tick wrap");
    check(!ci_expired(300, 0xFFFFFFF0UL, 200UL), "long timeout not due across wrap");
}

/* P1-MSHWRAP-16BIT-POLL-OVERFLOW: on the 16-bit guest int, the old
 * 300000 ms budget narrowed to -27680 and poll() blocked forever.
 * ci_poll_ms must stay int16_t-safe for the production defaults. */
static void test_poll_ms(void)
{
    unsigned long base = 100000UL;
    unsigned long t;
    static const unsigned long prods[] = { 300UL, 600UL, 3600UL };
    unsigned i;

    for (i = 0; i < sizeof prods / sizeof prods[0]; ++i) {
        int16_t ms = ci_poll_ms(prods[i], base, base);
        check(ms >= 0 && ms <= 30000, "production default stays in [0,30000]");
        check(ms == 30000, "production default clamps to 30000 at t=0");
    }
    check(ci_poll_ms(300, base, base + 270UL * 60UL) == 30000,
          "300 s: 30 s left is exactly the clamp");
    check(ci_poll_ms(300, base, base + 285UL * 60UL) == 15000,
          "300 s: 15 s left passes through");
    check(ci_poll_ms(600, base, base + 555UL * 60UL) == 30000,
          "600 s: 45 s left clamps");
    check(ci_poll_ms(600, base, base + 585UL * 60UL) == 15000,
          "600 s: 15 s left passes through");
    check(ci_poll_ms(3600, base, base + 3585UL * 60UL) == 15000,
          "3600 s: 15 s left passes through");
    check(ci_poll_ms(3600, base, base + 3600UL * 60UL) == 0,
          "3600 s: due is 0");
    /* Boundaries around the clamp. */
    check(ci_poll_ms(29, base, base) == 29000, "29 s under the clamp");
    check(ci_poll_ms(30, base, base) == 30000, "30 s exactly the clamp");
    check(ci_poll_ms(31, base, base) == 30000, "31 s clamps");
    check(ci_poll_ms(1, base, base) == 1000, "1 s");
    check(ci_poll_ms(2, base, base + 1UL) == 1984, "2 s minus 1 tick rounds up");
    check(ci_poll_ms(86400, base, base) == 30000, "one day clamps, no overflow");
    check(ci_poll_ms(86400, base, base + 86400UL * 60UL - 60UL) == 1000,
          "one day: last second");
    /* Sweep: never negative, never above the clamp, for any elapsed. */
    for (t = 0; t <= 3600UL * 60UL; t += 997UL) {
        int16_t ms = ci_poll_ms(3600, base, base + t);
        check(ms >= 0 && ms <= 30000, "3600 s sweep stays int16_t-safe");
    }
    check(sizeof(ci_poll_ms(300, base, base)) == sizeof(int16_t),
          "ci_poll_ms returns int16_t");
}

static void test_should_blank(void)
{
    unsigned long base = 5000UL, now = base + 2UL * 60UL;

    check(ci_should_blank(2, 0x80, base, now), "local console + expired -> blank");
    check(!ci_should_blank(2, 0x85, base, now), "SSC serial bypasses");
    check(!ci_should_blank(2, 0x8A, base, now), "PTY slave bypasses");
    check(!ci_should_blank(2, 0x86, base, now), "PTY master bypasses");
    check(!ci_should_blank(2, 1, base, now), "pipe bypasses");
    check(!ci_should_blank(0, 0x80, base, now), "disabled never blanks");
    check(!ci_should_blank(300, 0x80, base, now), "not yet idle enough");
}

/* A2-4135: Apple //e $C01A RDTEXT bit 7 = 1 in text, 0 in every graphics
 * mode.  Bits 0..6 are the floating bus and must be ignored. */
static void test_graphics_mode(void)
{
    check(ci_is_graphics_mode(0x00) == 1, "RDTEXT $00 (Lo-Res) is graphics");
    check(ci_is_graphics_mode(0x20) == 1, "RDTEXT $20 (high bits floating) is graphics");
    check(ci_is_graphics_mode(0x7F) == 1, "RDTEXT $7F (all low bits set) is graphics");
    check(ci_is_graphics_mode(0x80) == 0, "RDTEXT $80 is text");
    check(ci_is_graphics_mode(0xA0) == 0, "RDTEXT $A0 (floating bits) is text");
    check(ci_is_graphics_mode(0xFF) == 0, "RDTEXT $FF is text");
}

/* A2-4135: /tmp/crtblank.inhibit parser.  0 = manual inhibit
 * (empty/whitespace), 1 = PID-scoped inhibit 1..32767, -1 = malformed. */
static void test_inhibit_pid(void)
{
    int pid = 999;
    static const char no_nul[3] = { '4', '2', '\n' };
    static const char hb_lf[3] = { (char)0xB4, (char)0xB2, (char)0x8A };
    static const char hb_cr[3] = { (char)0xB4, (char)0xB2, (char)0x8D };
    static const char hb_cr_ascii[3] = { '4', '2', (char)0x8D };
    static const char hb_cr_only[1] = { (char)0x8D };
    static const char hb_blank_cr[2] = { (char)0xA0, (char)0x8D };
    static const char hb_blank_pid[5] = { (char)0xA0, (char)0xA0, '4', '2', (char)0x8D };
    static const char hb_space_pid[5] = { ' ', (char)0xB4, (char)0xB2, (char)0x8D, ' ' };
    static const char overlong[] = "                                 ";

    check(ci_parse_inhibit_pid("", 0, &pid) == 0 && pid == 0,
          "inhibit: empty -> manual (0)");
    check(ci_parse_inhibit_pid(" \t\r\n", 4, &pid) == 0 && pid == 0,
          "inhibit: whitespace-only -> manual (0)");
    check(ci_parse_inhibit_pid("42\n", 3, &pid) == 1 && pid == 42,
          "inhibit: 42 with newline -> PID 42");
    check(ci_parse_inhibit_pid("12345", 5, &pid) == 1 && pid == 12345,
          "inhibit: 12345 -> PID 12345");
    check(ci_parse_inhibit_pid("32767\n", 6, &pid) == 1 && pid == 32767,
          "inhibit: max PID 32767");
    check(ci_parse_inhibit_pid(" 42\r\n", 5, &pid) == 1 && pid == 42,
          "inhibit: surrounding whitespace accepted");
    check(ci_parse_inhibit_pid(no_nul, 3, &pid) == 1 && pid == 42,
          "inhibit: explicit length without NUL");
    check(ci_parse_inhibit_pid(hb_lf, 3, &pid) == 1 && pid == 42,
          "inhibit: high-bit digits + high-bit LF -> PID 42");
    check(ci_parse_inhibit_pid(hb_cr, 3, &pid) == 1 && pid == 42,
          "inhibit: high-bit digits + $8D CR -> PID 42");
    check(ci_parse_inhibit_pid(hb_cr_ascii, 3, &pid) == 1 && pid == 42,
          "inhibit: ASCII digits + $8D CR -> PID 42");
    check(ci_parse_inhibit_pid(hb_cr_only, 1, &pid) == 0 && pid == 0,
          "inhibit: lone $8D is manual inhibit");
    check(ci_parse_inhibit_pid(hb_blank_cr, 2, &pid) == 0 && pid == 0,
          "inhibit: high-bit space + $8D is manual inhibit");
    check(ci_parse_inhibit_pid(hb_blank_pid, 5, &pid) == 1 && pid == 42,
          "inhibit: high-bit leading spaces + PID 42");
    check(ci_parse_inhibit_pid(hb_space_pid, 5, &pid) == 1 && pid == 42,
          "inhibit: mixed 7-bit/high-bit digits and spaces");
    check(ci_parse_inhibit_pid(overlong, 33, &pid) == -1,
          "inhibit: >32 bytes rejected (no truncated-prefix parse)");
    check(ci_parse_inhibit_pid("0", 1, &pid) == -1,
          "inhibit: 0 is not a valid PID");
    check(ci_parse_inhibit_pid("-1", 2, &pid) == -1,
          "inhibit: negative is malformed");
    check(ci_parse_inhibit_pid("99999", 5, &pid) == -1,
          "inhibit: out-of-range PID is malformed");
    check(ci_parse_inhibit_pid("32768", 5, &pid) == -1,
          "inhibit: 32768 rejected");
    check(ci_parse_inhibit_pid("abc", 3, &pid) == -1,
          "inhibit: junk is malformed");
    check(ci_parse_inhibit_pid("12x\n", 4, &pid) == -1,
          "inhibit: trailing junk is malformed");
    check(ci_parse_inhibit_pid(NULL, 0, &pid) == -1, "inhibit: NULL buffer");
    check(ci_parse_inhibit_pid("42", 2, NULL) == -1, "inhibit: NULL out");
}

static void test_prompt(void)
{
    check(ci_tail_is_prompt("abc msh$ ", 9, "msh$ "), "tail ends with prompt");
    check(ci_tail_is_prompt("msh$ ", 5, "msh$ "), "whole tail is prompt");
    check(ci_tail_is_prompt("xmsh$ ", 6, "msh$ "), "prompt after other output");
    check(!ci_tail_is_prompt("msh$ abc", 8, "msh$ "), "echoed partial line is no prompt");
    check(!ci_tail_is_prompt("hi", 2, "msh$ "), "tail shorter than prompt");
    check(!ci_tail_is_prompt("msh$ ", 5, ""), "empty prompt never matches");
    check(!ci_tail_is_prompt(NULL, 5, "msh$ "), "NULL tail");
    check(!ci_tail_is_prompt("msh$ ", 5, NULL), "NULL prompt");
}

/* A2-1921: mshwrap now feeds the relay tail in bulk (ci_tail_feed).  The
 * bulk form must equal the byte-at-a-time rule -- drop the oldest byte when
 * full, append with the high bit masked -- for every chunk split. */
static void ref_tail_feed(char *tail, unsigned *len, const char *buf, unsigned n)
{
    unsigned i;

    for (i = 0; i < n; ++i) {
        if (*len == CI_TAIL_MAX) {
            memmove(tail, tail + 1, CI_TAIL_MAX - 1);
            *len = CI_TAIL_MAX - 1;
        }
        tail[(*len)++] = (char)(buf[i] & 0x7F);
    }
}

static void test_tail_feed(void)
{
    unsigned char src[700];
    unsigned i, k, bad = 0;

    for (i = 0; i < sizeof src; ++i)
        src[i] = (unsigned char)(i * 7u + (i >> 3) + 0x80u);   /* high bit set: maux text */
    for (k = 1; k <= CI_TAIL_MAX + 2; ++k) {
        char a[CI_TAIL_MAX], b[CI_TAIL_MAX];
        unsigned la = 0, lb = 0, off = 0;

        while (off < sizeof src) {
            unsigned n = (unsigned)(sizeof src - off) < k ? (unsigned)(sizeof src - off) : k;
            ci_tail_feed(a, &la, (const char *)src + off, n);
            ref_tail_feed(b, &lb, (const char *)src + off, n);
            if (la != lb || memcmp(a, b, la)) {
                bad = 1;
                break;
            }
            off += n;
        }
        if (bad)
            break;
    }
    check(!bad, "tail feed: bulk equals the byte-at-a-time rule for every split");

    {
        char t[CI_TAIL_MAX];
        unsigned len = 0;

        ci_tail_feed(t, &len, "x", 1);
        ci_tail_feed(t, &len, "msh$ ", 5);
        check(len == 6 && ci_tail_is_prompt(t, len, "msh$ "),
              "tail feed: a prompt split across chunks is still seen");
        ci_tail_feed(t, &len, "more output", 11);
        check(!ci_tail_is_prompt(t, len, "msh$ "), "tail feed: later output is no prompt");
    }
}

int main(void)
{
    test_prompt();
    test_tail_feed();
    test_parse();
    test_scan();
    test_kind();
    test_deadline();
    test_poll_ms();
    test_should_blank();
    test_graphics_mode();
    test_inhibit_pid();
    printf("crtidle_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
