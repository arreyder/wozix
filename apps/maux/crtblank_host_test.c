/* crtblank host unit test (A2-1468).
 *
 * Drives the exact core the guest builds (crtblank_core.h):
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I apps/maux \
 *       apps/maux/crtblank_host_test.c -o build/crtblank_host_test
 *
 * Covers the command line and timeout validation, the moving anchor's
 * bounds (80x24 and degenerate geometries: the last cell of a row and the
 * last row are never touched, so no autowrap and no scroll), the console
 * byte sequences (clear/move/MouseText glyph/HH:MM) and the small-buffer
 * refusals, plus the A2-4135 --inhibit/--allow/--status CLI actions with
 * the existing flags untouched.  Exit 0 iff every check passes.
 */
#include <stdio.h>
#include <string.h>

#include "crtblank_core.h"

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

/* Build argv[0] + the n arguments and call cb_parse. */
static int parse(int n, const char **args, struct cb_cfg *cfg)
{
    char *argv[8];
    int i;

    argv[0] = (char *)"crtblank";
    for (i = 0; i < n && i < 7; ++i)
        argv[i + 1] = (char *)args[i];
    return cb_parse(n + 1, argv, cfg);
}

static void test_parse(void)
{
    struct cb_cfg c;
    const char *t10[] = { "-t", "10" };
    const char *tmax[] = { "-t", "86400" };
    const char *tover[] = { "-t", "86401" };
    const char *tzero[] = { "-t", "0" };
    const char *tbad[] = { "-t", "abc" };
    const char *tneg[] = { "-t", "-5" };
    const char *tmiss[] = { "-t" };
    const char *tlng[] = { "--timeout", "42" };
    const char *teq[] = { "--timeout=42" };
    const char *teqbad[] = { "--timeout=" };
    const char *mt[] = { "--mousetext", "--clock" };
    const char *all[] = { "-n", "-m", "-c", "-t", "1" };
    const char *help[] = { "-h" };
    const char *help2[] = { "--help" };
    const char *bad[] = { "-z" };
    const char *bad2[] = { "--bogus" };
    const char *pos[] = { "foo" };
    const char *inh[] = { "--inhibit" };
    const char *alw[] = { "--allow" };
    const char *sta[] = { "--status" };
    const char *mix[] = { "--inhibit", "-n", "-m", "-c", "-t", "5" };

    check(parse(0, NULL, &c) == 0 && c.timeout == CB_DEFAULT_TIMEOUT &&
          !c.immediate && c.flags == CB_BLANK && c.action == CB_ACT_RUN,
          "defaults: 300 s, blank, no -n, run action");
    check(parse(2, t10, &c) == 0 && c.timeout == 10, "-t 10");
    check(parse(2, tmax, &c) == 0 && c.timeout == CB_MAX_TIMEOUT, "-t 86400");
    check(parse(2, tover, &c) == -1, "-t 86401 rejected");
    check(parse(2, tzero, &c) == -1, "-t 0 rejected");
    check(parse(2, tbad, &c) == -1, "-t abc rejected");
    check(parse(2, tneg, &c) == -1, "-t -5 rejected");
    check(parse(1, tmiss, &c) == -1, "-t without a value rejected");
    check(parse(2, tlng, &c) == 0 && c.timeout == 42, "--timeout 42");
    check(parse(1, teq, &c) == 0 && c.timeout == 42, "--timeout=42");
    check(parse(1, teqbad, &c) == -1, "--timeout= rejected");
    check(parse(2, mt, &c) == 0 && c.flags == (CB_GLYPH | CB_CLOCK),
          "--mousetext --clock combine");
    check(parse(5, all, &c) == 0 && c.immediate && c.flags == (CB_GLYPH | CB_CLOCK) &&
          c.timeout == 1, "-n -m -c -t 1 combine");
    check(parse(1, help, &c) == -2 && parse(1, help2, &c) == -2, "-h/--help -> usage");
    check(parse(1, bad, &c) == -1 && parse(1, bad2, &c) == -1 && parse(1, pos, &c) == -1,
          "unknown option and positional rejected");
    check(parse(1, inh, &c) == 0 && c.action == CB_ACT_INHIBIT &&
          c.timeout == CB_DEFAULT_TIMEOUT && !c.immediate && c.flags == CB_BLANK,
          "--inhibit action, other defaults intact");
    check(parse(1, alw, &c) == 0 && c.action == CB_ACT_ALLOW,
          "--allow action");
    check(parse(1, sta, &c) == 0 && c.action == CB_ACT_STATUS,
          "--status action");
    check(parse(6, mix, &c) == 0 && c.action == CB_ACT_INHIBIT &&
          c.immediate && c.flags == (CB_GLYPH | CB_CLOCK) && c.timeout == 5,
          "--inhibit combines with existing flags");
}

static void test_seconds(void)
{
    unsigned long v = 0;

    check(cb_parse_seconds("1", &v) && v == 1, "seconds 1");
    check(cb_parse_seconds("300", &v) && v == 300, "seconds 300");
    check(cb_parse_seconds("000300", &v) && v == 300, "seconds 000300");
    check(cb_parse_seconds("86400", &v) && v == 86400, "seconds 86400");
    check(!cb_parse_seconds("", &v), "seconds empty rejected");
    check(!cb_parse_seconds("0", &v), "seconds 0 rejected");
    check(!cb_parse_seconds("86401", &v), "seconds 86401 rejected");
    check(!cb_parse_seconds("12x", &v), "seconds 12x rejected");
    check(!cb_parse_seconds("+5", &v), "seconds +5 rejected");
    check(!cb_parse_seconds(" 5", &v), "seconds ' 5' rejected");
    check(!cb_parse_seconds("99999999999999999999", &v), "seconds overflow rejected");
}

static void test_mover(void)
{
    struct cb_mover m;
    unsigned long i, cycle;
    int bad = 0;

    /* 80x24, the two-cell MouseText glyph: x 0..78, then the next row. */
    cb_mover_init(&m, CB_GLYPH_LEN, 80);
    for (i = 0; i < 78; ++i)
        cb_mover_step(&m, 80, 24);
    check(m.x == 78 && m.y == 0, "80x24 width 2: last x is 78");
    cb_mover_step(&m, 80, 24);
    check(m.x == 0 && m.y == 1, "80x24 width 2: wraps to the next row");
    cb_mover_init(&m, CB_GLYPH_LEN, 80);
    cycle = 79UL * 24UL;
    for (i = 0; i < cycle; ++i) {
        cb_mover_step(&m, 80, 24);
        if ((unsigned)m.x + m.width > 80u || m.y >= 24u)
            bad = 1;
    }
    check(!bad, "80x24 width 2: every position stays on screen");
    check(m.x == 0 && m.y == 0, "80x24 width 2: a full cycle returns home");

    /* 40x24, the clock. */
    cb_mover_init(&m, CB_CLOCK_LEN, 40);
    bad = 0;
    for (i = 0; i < 36UL * 24UL; ++i) {
        cb_mover_step(&m, 40, 24);
        if ((unsigned)m.x + m.width > 40u || m.y >= 24u)
            bad = 1;
    }
    check(!bad && m.x == 0 && m.y == 0, "40x24 width 5: bounds and full cycle");

    /* 80x24, glyph + space + clock. */
    cb_mover_init(&m, CB_GLYPH_CLOCK_LEN, 80);
    bad = 0;
    for (i = 0; i < 73UL * 24UL; ++i) {
        cb_mover_step(&m, 80, 24);
        if ((unsigned)m.x + m.width > 80u || m.y >= 24u)
            bad = 1;
    }
    check(!bad && m.x == 0 && m.y == 0, "80x24 width 8: bounds and full cycle");

    /* Degenerate geometries must not leave the row. */
    cb_mover_init(&m, CB_GLYPH_CLOCK_LEN, 4);
    check(m.width == 4, "width is clamped to a narrower screen");
    for (i = 0; i < 8; ++i) {
        cb_mover_step(&m, 4, 3);
        if ((unsigned)m.x + m.width > 4u || m.y >= 3u)
            bad = 1;
    }
    check(m.x == 0 && m.y == 2, "4x3 clamped: only the row advances");
    cb_mover_init(&m, CB_CLOCK_LEN, 1);
    cb_mover_step(&m, 1, 1);
    check(m.x == 0 && m.y == 0, "1x1: stays at home");
}

static void test_sequences(void)
{
    char buf[32];
    char small[4];
    int n;

    n = cb_s_clear(buf, sizeof buf);
    check(n == 7 && strcmp(buf, "\033[2J\033[H") == 0, "clear is ESC[2J ESC[H");

    n = cb_s_move(buf, sizeof buf, 1, 1);
    check(n == 6 && strcmp(buf, "\033[1;1H") == 0, "move 1;1");
    n = cb_s_move(buf, sizeof buf, 24, 80);
    check(n == 8 && strcmp(buf, "\033[24;80H") == 0, "move 24;80");
    n = cb_s_move(buf, sizeof buf, 0, 0);
    check(n == 6 && strcmp(buf, "\033[1;1H") == 0, "move clamps 0;0 to 1;1");

    n = cb_s_glyph(buf, sizeof buf);
    check(n == 2 && (unsigned char)buf[0] == 0x40 && (unsigned char)buf[1] == 0x41,
          "glyph is the raw MouseText pair $40 $41");

    n = cb_fmt_clock(buf, sizeof buf, 0);
    check(n == 5 && strcmp(buf, "00:00") == 0, "clock 00:00");
    cb_fmt_clock(buf, sizeof buf, 59);
    check(strcmp(buf, "00:00") == 0, "clock 59 s");
    cb_fmt_clock(buf, sizeof buf, 60);
    check(strcmp(buf, "00:01") == 0, "clock 60 s");
    cb_fmt_clock(buf, sizeof buf, 3599);
    check(strcmp(buf, "00:59") == 0, "clock 3599 s");
    cb_fmt_clock(buf, sizeof buf, 3600);
    check(strcmp(buf, "01:00") == 0, "clock 3600 s");
    cb_fmt_clock(buf, sizeof buf, 86399);
    check(strcmp(buf, "23:59") == 0, "clock 86399 s");
    cb_fmt_clock(buf, sizeof buf, 86400);
    check(strcmp(buf, "00:00") == 0, "clock wraps at 24 h");
    cb_fmt_clock(buf, sizeof buf, 90061);
    check(strcmp(buf, "01:01") == 0, "clock 25 h 1 m");

    check(cb_s_clear(small, sizeof small) == -1, "clear refuses a 4-byte buffer");
    check(cb_s_move(small, sizeof small, 1, 1) == -1, "move refuses a 4-byte buffer");
    check(cb_s_glyph(small, 2) == -1, "glyph refuses a 2-byte buffer");
    check(cb_fmt_clock(small, 5, 0) == -1, "clock refuses a 5-byte buffer");
    {
        char eight[8];
        check(cb_s_clear(eight, sizeof eight) == 7 && eight[7] == '\0',
              "sequences NUL-terminate");
    }
}

static void test_modwatch(void)
{
    struct cb_modwatch w;
    int i, woke;

    /* Register decode: Open/Closed active-high, Shift active-low. */
    check(cb_mod_pressed(0x00, 0x00, 0x80) == 0, "mod: all at rest -> none pressed");
    check(cb_mod_pressed(0x80, 0x00, 0x80) == CB_MOD_OPEN, "mod: $C061 bit7 -> Open");
    check(cb_mod_pressed(0x00, 0x80, 0x80) == CB_MOD_CLOSED, "mod: $C062 bit7 -> Closed");
    check(cb_mod_pressed(0x00, 0x00, 0x00) == CB_MOD_SHIFT,
          "mod: $C063 bit7 clear (active-low) -> Shift");
    check(cb_mod_pressed(0x7F, 0xFF, 0xFF) == CB_MOD_CLOSED,
          "mod: low bits ignored, only bit7 counts");
    check(cb_mod_pressed(0x80, 0x80, 0x00) == CB_MOD_ALL, "mod: all three pressed");

    /* (a) Steady resting state never wakes, however long it is polled. */
    memset(&w, 0, sizeof w);
    woke = 0;
    for (i = 0; i < 100; ++i)
        woke |= cb_modwatch_update(&w, 0);
    check(!woke, "mod: steady resting state stays asleep (100 polls)");

    /* (b) Each modifier, pressed after entry, wakes after debounce --
     *     and a single-poll glitch (floating PB2) does not. */
    {
        static const unsigned char mods[3] = { CB_MOD_SHIFT, CB_MOD_OPEN, CB_MOD_CLOSED };
        static const char *names[3] = { "Shift", "Open-Apple", "Closed-Apple" };
        char what[64];
        int k;

        for (k = 0; k < 3; ++k) {
            memset(&w, 0, sizeof w);
            cb_modwatch_update(&w, 0);              /* seed at rest */
            snprintf(what, sizeof what, "mod: %s press wakes (debounced)", names[k]);
            check(!cb_modwatch_update(&w, mods[k]) &&
                  cb_modwatch_update(&w, mods[k]), what);
            memset(&w, 0, sizeof w);
            cb_modwatch_update(&w, 0);
            snprintf(what, sizeof what, "mod: %s single-poll glitch ignored", names[k]);
            check(!cb_modwatch_update(&w, mods[k]) &&
                  !cb_modwatch_update(&w, 0), what);
        }
    }

    /* Held at entry (or a stuck/floating line reading "pressed"): the
     * seeded baseline, so no wake until released and pressed again. */
    memset(&w, 0, sizeof w);
    woke = 0;
    for (i = 0; i < 10; ++i)
        woke |= cb_modwatch_update(&w, CB_MOD_ALL);
    check(!woke, "mod: all-held-at-entry baseline never wakes spuriously");
    check(!cb_modwatch_update(&w, 0), "mod: release after held-at-entry: no wake");
    check(!cb_modwatch_update(&w, CB_MOD_OPEN) &&
          cb_modwatch_update(&w, CB_MOD_OPEN),
          "mod: re-press after release wakes");

    /* Release alone never wakes (wake is on the press edge only). */
    memset(&w, 0, sizeof w);
    cb_modwatch_update(&w, CB_MOD_SHIFT);
    check(!cb_modwatch_update(&w, 0) && !cb_modwatch_update(&w, 0),
          "mod: release edge does not wake");
}

int main(void)
{
    test_modwatch();
    test_parse();
    test_seconds();
    test_mover();
    test_sequences();
    printf("crtblank_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
