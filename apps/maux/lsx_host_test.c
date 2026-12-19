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
    char nm[LSX_NAME_CAP], perm[11], date[17];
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
    lsx_format_date(0, date);
    check(strcmp(date, "----------------") == 0, "no date -> dashes");
    lsx_format_date(1700000000UL, date);
    check(strcmp(date, "2023-11-14 22:13") == 0, "epoch -> YYYY-MM-DD HH:MM");
    /* A2-1637: the same stamp in a zone, DST aware.  2024-03-10 08:00 UTC
     * is 03:00 CDT (-05:00) and 09:00 CET (+01:00); midnight UTC on
     * 2024-01-01 shifts back a day at UTC-06:00. */
    lsx_format_date_off(1710057600L, -5 * 3600L, date);
    check(strcmp(date, "2024-03-10 03:00") == 0, "CDT stamp");
    lsx_format_date_off(1710057600L, 3600L, date);
    check(strcmp(date, "2024-03-10 09:00") == 0, "CET stamp");
    lsx_format_date_off(1704067200L, -6 * 3600L, date);
    check(strcmp(date, "2023-12-31 18:00") == 0, "negative shift crosses a day");
    lsx_format_date_off(0, 0, date);
    check(strcmp(date, "----------------") == 0, "no date stays dashes");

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

    printf("lsx core tests: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
