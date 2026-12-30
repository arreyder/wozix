/* Host unit tests for the A2-655 libtui escape/box core (pure C; no SDK).
 * These are the exact byte strings the target library emits.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I sdk/maux/include tui_core_host_test.c
 */
#include <stdio.h>
#include <string.h>

#include "tui_core.h"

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

static void test_escapes(void)
{
    char b[32];
    int n;

    n = tui_s_move(b, sizeof b, 0, 0);
    check(n == 6 && strcmp(b, "\033[1;1H") == 0, "move 0,0 is ESC[1;1H");
    n = tui_s_move(b, sizeof b, 9, 39);
    check(n == 8 && strcmp(b, "\033[10;40H") == 0, "move 9,39 is ESC[10;40H");
    n = tui_s_move(b, sizeof b, -5, -3);
    check(n == 6 && strcmp(b, "\033[1;1H") == 0, "negative coordinates clamp to 1;1");

    n = tui_s_home(b, sizeof b);
    check(n == 3 && strcmp(b, "\033[H") == 0, "home is ESC[H");
    n = tui_s_clear(b, sizeof b);
    check(n == 7 && strcmp(b, "\033[2J\033[H") == 0, "clear is ESC[2J ESC[H");
    n = tui_s_clrtoeol(b, sizeof b);
    check(n == 3 && strcmp(b, "\033[K") == 0, "clrtoeol is ESC[K");

    n = tui_s_attr(b, sizeof b, TUI_ATTR_NORMAL);
    check(n == 4 && strcmp(b, "\033[0m") == 0, "attr normal is ESC[0m");
    n = tui_s_attr(b, sizeof b, TUI_ATTR_REVERSE);
    check(n == 4 && strcmp(b, "\033[7m") == 0, "attr reverse is ESC[7m");
    n = tui_s_attr(b, sizeof b, TUI_ATTR_BOLD);
    check(n == 4 && strcmp(b, "\033[1m") == 0, "attr bold is ESC[1m");
    n = tui_s_attr(b, sizeof b, 99);
    check(n == 4 && strcmp(b, "\033[0m") == 0, "an unknown attribute resets");

    n = tui_s_put(b, 4, "\033[2J\033[H");
    check(n == 3 && strcmp(b, "\033[2") == 0, "a short buffer truncates and reports the stored length");
    b[0] = 'x';
    n = tui_s_clear(b, 0);
    check(n == 0 && b[0] == 'x', "cap 0 writes nothing and returns 0");
}

static void test_box(void)
{
    struct tui_glyphs g;
    tui_glyphs_ascii(&g);
    char b[32];
    int n;

    check(g.tl == '+' && g.hz == '-' && g.vt == '|', "the ASCII glyph set is + - |");

    n = tui_s_top(b, sizeof b, &g, 6);
    check(n == 6 && strcmp(b, "+----+") == 0, "top of a 6-wide box is +----+");
    n = tui_s_bottom(b, sizeof b, &g, 6);
    check(n == 6 && strcmp(b, "+----+") == 0, "bottom of a 6-wide box");
    n = tui_s_sides(b, sizeof b, &g, 6);
    check(n == 6 && strcmp(b, "|    |") == 0, "interior row of a 6-wide box");
    n = tui_s_top(b, sizeof b, &g, 2);
    check(n == 2 && strcmp(b, "++") == 0, "a 2-wide box has no horizontal run");
    n = tui_s_top(b, sizeof b, &g, 1);
    check(n == 2 && strcmp(b, "++") == 0, "a width below 2 clamps to 2");
    n = tui_s_top(b, sizeof b, &g, 0);
    check(n == 2, "a zero width clamps to 2");
    n = tui_s_sides(b, sizeof b, &g, 1);
    check(n == 2 && strcmp(b, "||") == 0, "a 1-wide interior row is the two verticals");

    g.tl = 'A'; g.tr = 'B'; g.bl = 'C'; g.br = 'D'; g.hz = '='; g.vt = ':';
    n = tui_s_top(b, sizeof b, &g, 5);
    check(n == 5 && strcmp(b, "A===B") == 0, "a caller glyph set is used verbatim for the top");
    n = tui_s_bottom(b, sizeof b, &g, 5);
    check(n == 5 && strcmp(b, "C===D") == 0, "and for the bottom");
    n = tui_s_sides(b, sizeof b, &g, 5);
    check(n == 5 && strcmp(b, ":   :") == 0, "and for the interior");
}

int main(void)
{
    test_escapes();
    test_box();
    printf("tui_core: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
