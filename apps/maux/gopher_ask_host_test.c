/* gopher_ask_host_test.c -- host tests for the A2-674 Fun & Demo Batch 2 cores.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux gopher_ask_host_test.c
 *
 * The Gopher text protocol and the JSON/escape/wrap helpers are pure C, so the
 * test drives the same functions the Apple links and checks the exact fields
 * and bytes they produce.
 */
#include <stdio.h>
#include <string.h>

#include "gopher_core.h"
#include "ask_core.h"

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

/* --- A2-1614: the resolver-aware spec builder --- */
static int glit_calls, glit_rc;
static char glit_seen[64];       /* a copy: `host` lives in the caller's frame */

static int fake_literal(const char *host, char *out, unsigned cap)
{
    ++glit_calls;
    snprintf(glit_seen, sizeof glit_seen, "%s", host);
    if (glit_rc)
        return -1;
    snprintf(out, cap, "%s", "203.0.113.6");
    return 0;
}

static void test_gopher_spec(void)
{
    char spec[GOPHER_HOST_MAX + 24];

    glit_calls = 0;
    glit_rc = 0;
    check(gopher_spec("gopher.example.org", 0, fake_literal, spec, sizeof spec) == 0 &&
              strcmp(spec, "tcp://203.0.113.6:70") == 0 &&
              glit_calls == 1 && strcmp(glit_seen, "gopher.example.org") == 0,
          "gopher_spec: a name lands the dotted literal and the default port");
    check(gopher_spec("gopher.example.org", 105, fake_literal, spec, sizeof spec) == 0 &&
              strcmp(spec, "tcp://203.0.113.6:105") == 0,
          "gopher_spec: the item port survives the resolution");
    glit_rc = 1;
    check(gopher_spec("gone.example.org", 70, fake_literal, spec, sizeof spec) == -2 &&
              strcmp(spec, "tcp://gone.example.org:70") == 0,
          "gopher_spec: an unplaced name returns -2 and keeps the name");
    check(gopher_spec("h", 0, 0, spec, sizeof spec) == 0 &&
              strcmp(spec, "tcp://h:70") == 0,
          "gopher_spec: no resolver keeps the original name");
    check(gopher_spec("h", 0, 0, spec, 8) == -1,
          "gopher_spec: a spec too small for the port is refused");
    check(gopher_spec("", 0, fake_literal, spec, sizeof spec) == -1,
          "gopher_spec: an empty host is refused");
}

static void test_gopher(void)
{
    struct gopher_item it;
    char out[GOPHER_SEL_MAX];
    int pos, r;

    /* a plain menu line with all four fields */
    pos = 0;
    r = gopher_parse_line("1Gopher home\t/\tgopher.example.org\t70\r\n", 38, &pos, &it);
    check(r == 1, "gopher: a menu line parses");
    check(it.type == '1' && strcmp(it.display, "Gopher home") == 0,
          "gopher: the type and display");
    check(strcmp(it.selector, "/") == 0, "gopher: the selector");
    check(strcmp(it.host, "gopher.example.org") == 0 && it.port == 70,
          "gopher: the host and port");
    check(pos == 38, "gopher: the cursor is past the line");

    /* a missing port field defaults to 70 */
    pos = 0;
    r = gopher_parse_line("0A note\tnotes.txt\tgopher.example.org\r\n", 37, &pos, &it);
    check(r == 1 && it.port == 70 && strcmp(it.host, "gopher.example.org") == 0,
          "gopher: an absent port defaults to 70");

    /* a non-default port is read */
    pos = 0;
    r = gopher_parse_line("7Search\t/search\ts.example.org\t105\r\n", 35, &pos, &it);
    check(r == 1 && it.type == '7' && it.port == 105, "gopher: a non-default port");

    /* LF-only lines are accepted; blank lines are skipped */
    pos = 0;
    r = gopher_parse_line("\n\n1Dir\t/dir\th\t70\n", 16, &pos, &it);
    check(r == 1 && it.type == '1' && it.port == 70, "gopher: blank lines are skipped");

    /* fewer than three fields is malformed */
    pos = 0;
    r = gopher_parse_line("junk line\r\n", 11, &pos, &it);
    check(r == -1, "gopher: a line without tabs is malformed");
    check(pos == 11, "gopher: a malformed line advances the cursor");

    /* the end of the buffer is not an item */
    pos = 0;
    r = gopher_parse_line("1x\ta\tb\t70\r\n", 11, &pos, &it);
    check(r == 1 && pos == 11, "gopher: a well-formed line then eof");
    r = gopher_parse_line("1x\ta\tb\t70\r\n", 11, &pos, &it);
    check(r == 0 && pos == 11, "gopher: the end of the buffer is 0");

    /* an empty display is allowed */
    pos = 0;
    r = gopher_parse_line("i\tfake\t(null)\t1\r\n", 17, &pos, &it);
    check(r == 1 && it.display[0] == '\0' && it.type == 'i',
          "gopher: an empty display parses");

    check(strcmp(gopher_badge('1'), "[DIR]") == 0, "gopher: badge for a directory");
    check(strcmp(gopher_badge('0'), "[TXT]") == 0, "gopher: badge for text");
    check(strcmp(gopher_badge('i'), "[INF]") == 0, "gopher: badge for info");
    check(strcmp(gopher_badge('7'), "[QRY]") == 0, "gopher: badge for a query");
    check(strcmp(gopher_badge('x'), "[UNK]") == 0, "gopher: badge for the unknown");

    /* the UTF-8 -> ASCII fallback */
    check(gopher_ascii_line("caf\xc3\xa9 latte\n", 12, out, sizeof out) == 11 &&
          strcmp(out, "caf?? latte") == 0, "gopher: non-ASCII becomes '?'");
    check(gopher_ascii_line("a\tb\tc\r\n", 7, out, sizeof out) == 5 &&
          strcmp(out, "a b c") == 0, "gopher: tabs become spaces and CRLF ends the line");
    check(gopher_ascii_line("hi", 2, out, 2) == -1, "gopher: a short buffer is refused");

    /* A2-728: a line longer than the display buffer used to be dropped
     * whole by gp_dump_text. Slicing it into cap-sized converted chunks
     * (the app's fix) must reproduce the full conversion with nothing
     * lost, including the tab/high-byte fallbacks at slice edges. */
    {
        static char longline[300];
        static char joined[300];
        int i, off, jlen = 0, chunks = 0;

        for (i = 0; i < 250; i++)
            longline[i] = (char)('a' + (i % 26));
        longline[95] = '\t';            /* exactly at the first slice edge */
        longline[96] = (char)0xc3;      /* first byte of the second slice */
        longline[250] = '\r';
        longline[251] = '\n';
        {
            char disp[GOPHER_DISPLAY_MAX];

            check(gopher_ascii_line(longline, 252, disp, sizeof disp) == -1,
                  "gopher: one-shot conversion of an over-long line is refused");
        }
        for (off = 0; off < 250;) {
            int chunk = 250 - off, clen;
            char piece[GOPHER_DISPLAY_MAX];

            if (chunk > GOPHER_DISPLAY_MAX - 1)
                chunk = GOPHER_DISPLAY_MAX - 1;
            clen = gopher_ascii_line(longline + off, chunk, piece, sizeof piece);
            check(clen == chunk, "gopher: a cap-sized slice converts whole");
            memcpy(joined + jlen, piece, (unsigned)clen);
            jlen += clen;
            off += chunk;
            chunks++;
        }
        joined[jlen] = '\0';
        check(jlen == 250 && chunks == 3 && joined[95] == ' ' &&
              joined[96] == '?',
              "gopher: chunked conversion loses nothing across slices");
    }

    /* the traversal guard */
    check(gopher_path_ok("/status") == 1, "gopher: a plain selector is safe");
    check(gopher_path_ok("notes.txt") == 1, "gopher: a relative name is safe");
    check(gopher_path_ok("a/b/c") == 1, "gopher: a nested selector is safe");
    check(gopher_path_ok("..") == 0, "gopher: '..' is rejected");
    check(gopher_path_ok("a/../etc/passwd") == 0, "gopher: an embedded '..' is rejected");
    check(gopher_path_ok("a/..") == 0, "gopher: a trailing '..' is rejected");
    check(gopher_path_ok("//etc") == 0, "gopher: '//' is rejected");
    check(gopher_path_ok("") == 0, "gopher: an empty selector is rejected");
    check(gopher_path_ok("a/x..y") == 1, "gopher: '..' inside a name is safe");

    /* the menu line builder round-trips through the parser */
    r = gopher_menu_line('1', "Root", "/", "gopher.example.org", 70, out, sizeof out);
    check(r > 0 && strcmp(out, "1Root\t/\tgopher.example.org\t70\r\n") == 0,
          "gopher: menu_line builds the exact bytes");
    pos = 0;
    check(gopher_parse_line(out, r, &pos, &it) == 1 &&
          it.type == '1' && strcmp(it.display, "Root") == 0 &&
          strcmp(it.selector, "/") == 0 && it.port == 70,
          "gopher: a built menu line parses back");
    check(gopher_menu_line('0', "x", "s", "h", 0, out, sizeof out) > 0 &&
          strstr(out, "\t70\r\n") != 0, "gopher: menu_line defaults port 0 to 70");
    check(gopher_menu_line('0', "x", "s", "h", 70, out, 4) == -1,
          "gopher: menu_line refuses a short buffer");
}

static void test_ask(void)
{
    char out[512], wrapped[512];
    int n;

    n = ask_json_escape("hi \"there\"", 10, out, sizeof out);
    check(n == 12 && strcmp(out, "hi \\\"there\\\"") == 0,
          "ask: quotes and the surrounding escapes");
    n = ask_json_escape("a\nb\tc\\", 6, out, sizeof out);
    check(n > 0 && strcmp(out, "a\\nb\\tc\\\\") == 0,
          "ask: newline, tab and a trailing backslash are escaped");
    n = ask_json_escape("\x01", 1, out, sizeof out);
    check(strcmp(out, "\\u0001") == 0, "ask: a control byte becomes \\u00XX");
    n = ask_json_escape("caf\xc3\xa9", 5, out, sizeof out);
    check(strcmp(out, "caf??") == 0, "ask: non-ASCII becomes '?'");
    check(ask_json_escape("abc", 3, out, 3) == -1, "ask: a short escape buffer is refused");

    n = ask_request("llama3.2", "2+2", out, sizeof out);
    check(n == (int)strlen("{\"model\":\"llama3.2\",\"prompt\":\"2+2\",\"stream\":false}") &&
          strcmp(out, "{\"model\":\"llama3.2\",\"prompt\":\"2+2\",\"stream\":false}") == 0,
          "ask: the request body is exact");
    n = ask_request("m", "say \"hi\"", out, sizeof out);
    check(n > 0 && strstr(out, "\\\"hi\\\"") != 0 && strstr(out, "\"stream\":false}") != 0,
          "ask: the prompt is escaped in the request");

    n = ask_response("{\"model\":\"m\",\"response\":\"hello\\nworld\",\"done\":true}",
                     (int)strlen("{\"model\":\"m\",\"response\":\"hello\\nworld\",\"done\":true}"),
                     out, sizeof out);
    check(n == 11 && strcmp(out, "hello\nworld") == 0, "ask: the response is extracted and \\n decoded");
    n = ask_response("{\"response\": \"a \\\"q\\\" b \\u0041\"}",
                     (int)strlen("{\"response\": \"a \\\"q\\\" b \\u0041\"}"), out, sizeof out);
    check(n > 0 && strcmp(out, "a \"q\" b A") == 0, "ask: escapes and a \\u escape decode");
    n = ask_response("{\"response\":\"\xc3\xa9\"}", 17, out, sizeof out);
    check(n == 2 && strcmp(out, "??") == 0, "ask: non-ASCII response bytes become '?'");
    check(ask_response("{\"done\":true}", 13, out, sizeof out) == -1,
          "ask: a missing response key is -1");
    check(ask_response("{\"response\":\"ab\"}", 16, out, 2) == -1,
          "ask: a short response buffer is refused");
    /* A2-728: a reply truncated at the 8 KiB buffer (mid-string) must
     * degrade to the partial response, never crash or run past out[];
     * ask.c now also prints a truncation note when its buffer filled. */
    n = ask_response("{\"response\":\"hello wor",
                     (int)strlen("{\"response\":\"hello wor"), out, sizeof out);
    check(n == 9 && strcmp(out, "hello wor") == 0,
          "ask: a truncated string yields its partial response");

    n = ask_wrap("one two three four", 18, 10, wrapped, sizeof wrapped);
    check(strcmp(wrapped, "one two\nthree four") == 0, "ask: wrap moves an overflowing word down");
    n = ask_wrap("a\nb", 3, 10, wrapped, sizeof wrapped);
    check(strcmp(wrapped, "a\nb") == 0, "ask: an explicit newline is preserved");
    n = ask_wrap("abcdefghijk", 11, 5, wrapped, sizeof wrapped);
    check(strcmp(wrapped, "abcdefghijk") == 0, "ask: a long word is not broken");
    check(ask_wrap("a b", 3, 0, wrapped, sizeof wrapped) == -1,
          "ask: a zero width is refused");
    (void)n;
}

int main(void)
{
    test_gopher();
    test_gopher_spec();
    test_ask();
    printf("gopher_ask: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
