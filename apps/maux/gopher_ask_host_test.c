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

int main(void)
{
    test_gopher();
    printf("gopher_ask: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
