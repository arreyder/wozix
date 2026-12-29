/* lsx_host_test.c -- host unit tests for the lsx core (A2-894).
 *
 * Covers the entry cap (A2-704 truncated a listing at 128, which cut /bin's
 * 168 programs), the once-per-run uid/gid name table and the pure formatters.
 * lsx_core.h has no I/O, so this links nothing else. */
#include <stdio.h>
#include <string.h>

#include "lsx_core.h"

static int failures;

static void check(int ok, const char *what)
{
    if (ok) {
        printf("  ok   %s\n", what);
    } else {
        printf("  FAIL %s\n", what);
        failures++;
    }
}

static char names[LSX_MAX_ENTRIES][LSX_NAME_CAP];

int main(void)
{
    struct lsx_opts o;
    struct lsx_idtab t;
    char nm[LSX_NAME_CAP], perm[11], date[13];
    int count = 0, trunc = 0, first, i;

    printf("lsx core tests (A2-894)\n");

    /* ---- the entry cap: 128 -> 256 ---- */
    check(LSX_MAX_ENTRIES == 256, "entry cap raised to 256 (was 128)");
    for (i = 0; i < 180; i++) {
        snprintf(nm, sizeof nm, "prog%03d", i);
        if (!lsx_add_name(names, &count, nm))
            trunc = 1;
    }
    check(count == 180 && !trunc, "180 entries collected, no truncation");
    for (; i < LSX_MAX_ENTRIES; i++) {
        snprintf(nm, sizeof nm, "fill%03d", i);
        if (!lsx_add_name(names, &count, nm))
            trunc = 1;
    }
    check(count == LSX_MAX_ENTRIES && !trunc, "the full cap still fits");
    check(!lsx_add_name(names, &count, "overflow") && count == LSX_MAX_ENTRIES,
          "the entry past the cap is refused and reported");
    {
        static char one[1][LSX_NAME_CAP];
        const char *longname = "a-very-long-name-abcdefghijklmnopqrstuvwxyz";
        int n = 0, len = 0;
        check(lsx_add_name(one, &n, longname) && n == 1, "a long name is stored");
        for (i = 0; i < LSX_NAME_CAP; i++)
            if (one[0][i] == '\0')
                break;
        len = i;
        check(len == LSX_NAME_CAP - 1 &&
              strncmp(one[0], longname, LSX_NAME_CAP - 1) == 0,
              "names are copied bounded (31 + NUL)");
    }

    /* ---- sorting, including past the old 128 boundary ---- */
    lsx_sort_names(names, count);
    {
        int sorted = 1;
        for (i = 1; i < count; i++)
            if (strcmp(names[i - 1], names[i]) > 0)
                sorted = 0;
        check(sorted, "256 names sort in order");
        check(strcmp(names[0], "fill180") == 0 &&
              strcmp(names[count - 1], "prog179") == 0,
              "sorted ends are the expected names");
    }

    /* ---- the uid/gid name table ---- */
    lsx_idtab_init(&t);
    check(lsx_idtab_get(&t, 0) == NULL, "an unloaded table answers nothing");
    {
        static const char pw[] =
            "root:x:0:0:root:/root:/bin/msh\n"
            "guest:x:10:10::/root:\n"
            "#comment:x:99:99::/:\n";
        lsx_idtab_load(&t, pw, (int)(sizeof pw - 1));
        check(t.n == 2 && t.loaded, "comment lines are not users");
        check(lsx_idtab_get(&t, 0) && strcmp(lsx_idtab_get(&t, 0), "root") == 0,
              "uid 0 -> root");
        check(lsx_idtab_get(&t, 10) && strcmp(lsx_idtab_get(&t, 10), "guest") == 0,
              "uid 10 -> guest");
        check(lsx_idtab_get(&t, 7) == NULL, "an unknown uid has no name");
    }
    {
        static const char gr[] = "root:x:0:\nwheel:x:15:root\n";
        lsx_idtab_load(&t, gr, (int)(sizeof gr - 1));
        check(lsx_idtab_get(&t, 15) && strcmp(lsx_idtab_get(&t, 15), "wheel") == 0,
              "gid 15 -> wheel");
    }
    lsx_idtab_load(&t, NULL, -1);
    check(t.loaded && t.n == 0 && lsx_idtab_get(&t, 0) == NULL,
          "a missing file loads empty, so misses are not retried");

    /* ---- the formatters ---- */
    lsx_perm_string(0040755u, perm);
    check(strcmp(perm, "drwxr-xr-x") == 0, "perm: directory");
    lsx_perm_string(0104755u, perm);
    check(strcmp(perm, "-rwsr-xr-x") == 0, "perm: setuid s");
    lsx_perm_string(0041777u, perm);
    check(strcmp(perm, "drwxrwxrwt") == 0, "perm: sticky t");
    /* A2-4194: 12-char POSIX date/time: Mon DD HH:MM when recent,
     * Mon DD  YYYY when old/future (or clock unset), 12 dashes when zero. */
    lsx_format_date(0, 1700000000L, date);
    check(strcmp(date, "------------") == 0 && strlen(date) == 12,
          "no date -> 12 dashes");
    lsx_format_date(1700000000UL, 1700100000UL, date);
    check(strcmp(date, "Nov 14 22:13") == 0 && strlen(date) == 12,
          "recent epoch -> Mon DD HH:MM (12 chars)");
    lsx_format_date(1700000000UL, 1800000000UL, date);
    check(strcmp(date, "Nov 14  2023") == 0 && strlen(date) == 12,
          "old epoch -> Mon DD  YYYY (12 chars)");
    lsx_format_date(1710057600UL, 1700000000UL, date);
    check(strcmp(date, "Mar 10  2024") == 0 && strlen(date) == 12,
          "future epoch -> Mon DD  YYYY (12 chars)");
    lsx_format_date(1700000000UL, 1700000000L + 15552000L, date);
    check(strcmp(date, "Nov 14 22:13") == 0,
          "180-day boundary stays recent");
    lsx_format_date(1700000000UL, 1700000000L + 15552001L, date);
    check(strcmp(date, "Nov 14  2023") == 0,
          "one second past 180 days is old");
    lsx_format_date(1700000000UL, 0, date);
    check(strcmp(date, "Nov 14  2023") == 0,
          "clock unset (now == 0) falls back to year");
    /* A2-1637: the same stamp in a zone, DST aware.  2024-03-10 08:00 UTC
     * is 03:00 CDT (-05:00) and 09:00 CET (+01:00); midnight UTC on
     * 2024-01-01 shifts back a day at UTC-06:00. */
    lsx_format_date_off(1710057600L, -5 * 3600L, 1710060000L, date);
    check(strcmp(date, "Mar 10 03:00") == 0 && strlen(date) == 12,
          "CDT stamp recent");
    lsx_format_date_off(1710057600L, 3600L, 1710060000L, date);
    check(strcmp(date, "Mar 10 09:00") == 0, "CET stamp recent");
    lsx_format_date_off(1704067200L, -6 * 3600L, 1704070000L, date);
    check(strcmp(date, "Dec 31 18:00") == 0,
          "negative shift crosses a day");
    lsx_format_date_off(1710057600L, -5 * 3600L, 0, date);
    check(strcmp(date, "Mar 10  2024") == 0,
          "zone stamp with unset clock uses year");
    lsx_format_date_off(0, 0, 1700000000L, date);
    check(strcmp(date, "------------") == 0, "no date stays 12 dashes");

    /* ---- option parsing ---- */
    {
        char *argv[] = { (char *)"lsx", (char *)"-l", (char *)"-n", (char *)"--" };
        check(lsx_parse(4, argv, &o, &first) == 0 && o.long_fmt && o.numeric &&
              first == 4, "parse -l -n --");
    }
    {
        char *argv[] = { (char *)"lsx", (char *)"-Z" };
        check(lsx_parse(2, argv, &o, &first) != 0, "an unknown flag is refused");
    }

    /* ---- A2-1470: --color gate ---- */
    {
        char *a1[] = { (char *)"lsx", (char *)"--color=always", (char *)"/bin" };
        char *a2[] = { (char *)"lsx", (char *)"--color=never", (char *)"/bin" };
        char *a3[] = { (char *)"lsx", (char *)"--color", (char *)"/bin" };
        char *a4[] = { (char *)"lsx", (char *)"--color=bogus", (char *)"/bin" };
        check(lsx_parse(3, a1, &o, &first) == 0 && o.color_mode == COLOR_ALWAYS && first == 2,
              "--color=always parses and is not an operand");
        check(lsx_parse(3, a2, &o, &first) == 0 && o.color_mode == COLOR_NEVER,
              "--color=never parses");
        check(lsx_parse(3, a3, &o, &first) == 0 && o.color_mode == COLOR_AUTO,
              "bare --color means auto");
        check(lsx_parse(3, a4, &o, &first) != 0, "--color=bogus is refused");
        check(color_gate_on(COLOR_AUTO, 1, "xterm-256color", 0) == 1, "auto: tty + xterm TERM is on");
        check(color_gate_on(COLOR_AUTO, 1, "vt100", 0) == 1, "auto: tty + vt100 TERM is on");
        check(color_gate_on(COLOR_AUTO, 1, (char *)0, 0) == 0, "auto: local console (no TERM) stays clean");
        check(color_gate_on(COLOR_AUTO, 1, "apple2e", 0) == 0, "auto: unknown TERM stays clean");
        check(color_gate_on(COLOR_AUTO, 0, "xterm", 0) == 0, "auto: piped stdout stays clean");
        check(color_gate_on(COLOR_AUTO, 1, "xterm", 1) == 0, "auto: NO_COLOR stays clean");
        check(color_gate_on(COLOR_ALWAYS, 0, (char *)0, 1) == 1, "always: explicit request wins");
        check(color_gate_on(COLOR_NEVER, 1, "xterm", 0) == 0, "never: always off");
        check(!strcmp(lsx_color_escape(1, 1), "\033[1;34m"), "dir escape is bold blue");
        check(!strcmp(lsx_color_escape(3, 1), "\033[1;32m"), "exec escape is bold green");
        check(!strcmp(lsx_color_escape(1, 0), ""), "color off emits no escape");
    }

    /* ---- A2-1841: multi-column layout + $COLUMNS ---- */
    {
        /* eight names (the host ls -C probe): widths 5,4,4,3,5,3,5,3 */
        static const unsigned char w8[8] = { 5, 4, 4, 3, 5, 3, 5, 3 };
        struct lx_cell cs[8];
        unsigned char colw[LSX_MAX_COLS];
        int i2, cols;
        const char *nm8[8] = { "eight", "five", "four", "one",
                               "seven", "six", "three", "two" };
        for (i2 = 0; i2 < 8; i2++) {
            cs[i2].name = nm8[i2];
            cs[i2].ino = 0;
            cs[i2].kind = 0;
            cs[i2].w = w8[i2];
        }
        cols = lsx_cols(cs, 8, 12, colw, LSX_MAX_COLS);
        check(cols == 2 && colw[0] == 5 && colw[1] == 5,
              "cols: 8 names/12 -> 2 columns (5,5)");
        cols = lsx_cols(cs, 8, 20, colw, LSX_MAX_COLS);
        check(cols == 3 && colw[0] == 5 && colw[1] == 5 && colw[2] == 5,
              "cols: 8 names/20 -> 3 columns (5,5,5)");
        cols = lsx_cols(cs, 8, 25, colw, LSX_MAX_COLS);
        check(cols == 4 && colw[0] == 5 && colw[1] == 4 && colw[2] == 5 &&
              colw[3] == 5, "cols: 8 names/25 -> 4 columns (5,4,5,5)");
        cols = lsx_cols(cs, 8, 46, colw, LSX_MAX_COLS);
        check(cols == 8, "cols: 8 names/46 -> one row of 8");
        cols = lsx_cols(cs, 8, 2, colw, LSX_MAX_COLS);
        check(cols == 1, "cols: width 2 -> one per line");
        cols = lsx_cols(cs, 1, 80, colw, LSX_MAX_COLS);
        check(cols == 1, "cols: a single cell stays one column");
        cols = lsx_cols(cs, 0, 80, colw, LSX_MAX_COLS);
        check(cols == 1, "cols: no cells does not divide by zero");
    }
    {
        /* 5 cells, 15 columns: 5 columns do not fit (1+1+1+1+4+8=16);
         * 4 columns do (1+2+1+2+4+2+0 empty=12), matching the reference. */
        struct lx_cell cs[5];
        unsigned char colw[LSX_MAX_COLS];
        int cols, i2;
        for (i2 = 0; i2 < 5; i2++) {
            cs[i2].name = "n";
            cs[i2].ino = 0;
            cs[i2].kind = 0;
            cs[i2].w = (i2 == 4) ? 4 : 1;
        }
        cols = lsx_cols(cs, 5, 15, colw, LSX_MAX_COLS);
        check(cols == 4 && colw[0] == 1 && colw[1] == 1 && colw[2] == 4 &&
              colw[3] == 0, "cols: trailing empty column is allowed");
        cols = lsx_cols(cs, 5, 16, colw, LSX_MAX_COLS);
        check(cols == 5, "cols: one more column at the exact fit");
    }
    check(lsx_parse_width("80", 7) == 80, "width: 80");
    check(lsx_parse_width("020", 7) == 20, "width: leading zeros");
    check(lsx_parse_width((char *)0, 7) == 7, "width: unset -> fallback");
    check(lsx_parse_width("", 7) == 7, "width: empty -> fallback");
    check(lsx_parse_width("abc", 7) == 7, "width: garbage -> fallback");
    check(lsx_parse_width("12x", 7) == 7, "width: trailing garbage -> fallback");
    check(lsx_parse_width("0", 7) == 7, "width: zero -> fallback");
    check(lsx_parse_width("999999", 7) == 7, "width: overflow -> fallback");
    check(lsx_parse_width("99999", 7) == LSX_MAX_WIDTH, "width: clamp");
    {
        struct lx_cell cs[3];
        cs[0].name = "ccc"; cs[0].ino = 3; cs[0].kind = 1; cs[0].w = 3;
        cs[1].name = "aaa"; cs[1].ino = 1; cs[1].kind = 0; cs[1].w = 3;
        cs[2].name = "bbb"; cs[2].ino = 2; cs[2].kind = 3; cs[2].w = 3;
        lsx_sort_cells(cs, 3);
        check(!strcmp(cs[0].name, "aaa") && cs[0].ino == 1 &&
              cs[0].kind == 0, "cells sort by name and move whole");
        check(!strcmp(cs[2].name, "ccc") && cs[2].kind == 1 &&
              cs[2].ino == 3, "cells sort: tail fields follow");
    }
    /* A2-2026: full 256-cell index sort keeps every field and stable order. */
    {
        static struct lx_cell cs[LSX_MAX_ENTRIES];
        static char sn[LSX_MAX_ENTRIES][LSX_NAME_CAP];
        int i2, sorted = 1;
        for (i2 = 0; i2 < LSX_MAX_ENTRIES; i2++) {
            int v = (i2 * 73 + 11) % LSX_MAX_ENTRIES;
            snprintf(sn[i2], sizeof sn[i2], "n%03d", v);
            cs[i2].name = sn[i2];
            cs[i2].ino = (unsigned long)v;
            cs[i2].kind = (unsigned char)(v & 3);
            cs[i2].w = (unsigned char)(v & 7);
        }
        lsx_sort_cells(cs, LSX_MAX_ENTRIES);
        for (i2 = 1; i2 < LSX_MAX_ENTRIES; i2++)
            if (strcmp(cs[i2 - 1].name, cs[i2].name) > 0)
                sorted = 0;
        check(sorted, "256 cells sort in order");
        check(!strcmp(cs[0].name, "n000") && cs[0].ino == 0 &&
              cs[0].kind == 0 && cs[0].w == 0,
              "cells sort: first cell metadata preserved");
        check(!strcmp(cs[255].name, "n255") && cs[255].ino == 255 &&
              cs[255].kind == 3 && cs[255].w == 7,
              "cells sort: last cell metadata preserved");
    }
    {
        struct lx_cell cs[4];
        cs[0].name = "same"; cs[0].ino = 40; cs[0].kind = 1; cs[0].w = 1;
        cs[1].name = "same"; cs[1].ino = 10; cs[1].kind = 2; cs[1].w = 2;
        cs[2].name = "same"; cs[2].ino = 30; cs[2].kind = 3; cs[2].w = 3;
        cs[3].name = "same"; cs[3].ino = 20; cs[3].kind = 0; cs[3].w = 4;
        lsx_sort_cells(cs, 4);
        check(cs[0].ino == 40 && cs[1].ino == 10 && cs[2].ino == 30 &&
              cs[3].ino == 20, "cells sort is stable for duplicate names");
    }
    {
        char *a5[] = { (char *)"lsx", (char *)"-C", (char *)"/bin" };
        char *a6[] = { (char *)"lsx", (char *)"-C1", (char *)"/bin" };
        char *a7[] = { (char *)"lsx", (char *)"-1C", (char *)"/bin" };
        check(lsx_parse(3, a5, &o, &first) == 0 && o.multi_col &&
              !o.one_per_line, "-C sets multi-column");
        check(lsx_parse(3, a6, &o, &first) == 0 && !o.multi_col &&
              o.one_per_line, "-C1: -1 wins (last flag)");
        check(lsx_parse(3, a7, &o, &first) == 0 && o.multi_col &&
              !o.one_per_line, "-1C: -C wins (last flag)");
    }

    printf("lsx core tests: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
