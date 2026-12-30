/* nice_host_test.c -- nice_core.h on the host (A2-1619): the nice/renice
 * argument grammar, the number parser's bounds, and the kernel clamp model
 * renice reports against. */
#include <stdio.h>
#include <string.h>

#include "cli_help.h"
#include "nice_core.h"

static int checks, failed;

#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

#define ARGV(...) char *av[] = { __VA_ARGS__, 0 }; int ac = (int)(sizeof av / sizeof av[0]) - 1

static int np(int *adj, int *cmd, char **av, int ac)
{
    struct nice_args a;
    int r = nice_parse(ac, av, &a);
    *adj = a.adj;
    *cmd = a.cmd;
    return r;
}

int main(void)
{
    int v, adj, cmd;

    /* numbers */
    CHECK(nice_num("10", &v) && v == 10, "10");
    CHECK(nice_num("+7", &v) && v == 7, "+7");
    CHECK(nice_num("-20", &v) && v == -20, "-20");
    CHECK(nice_num("0", &v) && v == 0, "0");
    CHECK(nice_num("999999999999", &v) && v == NICE_LIMIT, "huge -> %d", v);
    CHECK(nice_num("-999999999999", &v) && v == -NICE_LIMIT, "-huge -> %d", v);
    CHECK(!nice_num("", &v) && !nice_num("-", &v) && !nice_num("+", &v) &&
          !nice_num("1x", &v) && !nice_num("x", &v) && !nice_num(0, &v) &&
          !nice_num("--1", &v) && !nice_num(" 1", &v), "non-numbers refused");

    /* clamp (the kernel's, b1_nice) */
    CHECK(nice_clamp(-21) == -20 && nice_clamp(-40) == -20 && nice_clamp(-20) == -20 &&
          nice_clamp(19) == 19 && nice_clamp(20) == 19 && nice_clamp(40) == 19 &&
          nice_clamp(0) == 0 && nice_clamp(-1) == -1, "clamp -20..19");

    /* nice */
    { ARGV("nice"); CHECK(!np(&adj, &cmd, av, ac) && cmd == 1 && cmd >= ac, "bare nice prints"); }
    { ARGV("nice", "ps"); CHECK(!np(&adj, &cmd, av, ac) && adj == 10 && cmd == 1, "default +10"); }
    { ARGV("nice", "-n", "5", "ps", "-x");
      CHECK(!np(&adj, &cmd, av, ac) && adj == 5 && cmd == 3, "-n 5 (adj %d cmd %d)", adj, cmd); }
    { ARGV("nice", "-n5", "ps"); CHECK(!np(&adj, &cmd, av, ac) && adj == 5 && cmd == 2, "-n5"); }
    { ARGV("nice", "-n", "-15", "ps"); CHECK(!np(&adj, &cmd, av, ac) && adj == -15 && cmd == 3, "-n -15"); }
    { ARGV("nice", "-5", "ps"); CHECK(!np(&adj, &cmd, av, ac) && adj == 5 && cmd == 2, "-5 = +5"); }
    { ARGV("nice", "--5", "ps"); CHECK(!np(&adj, &cmd, av, ac) && adj == -5 && cmd == 2, "--5 = -5"); }
    { ARGV("nice", "--", "-weird"); CHECK(!np(&adj, &cmd, av, ac) && adj == 10 && cmd == 2, "-- ends options"); }
    { ARGV("nice", "-n", "10", "nice", "-n", "3", "x");
      CHECK(!np(&adj, &cmd, av, ac) && adj == 10 && cmd == 3, "options stop at the command"); }
    { ARGV("nice", "-n"); CHECK(np(&adj, &cmd, av, ac) < 0, "-n needs a value"); }
    { ARGV("nice", "-n", "x", "ps"); CHECK(np(&adj, &cmd, av, ac) < 0, "-n x refused"); }
    { ARGV("nice", "-q", "ps"); CHECK(np(&adj, &cmd, av, ac) < 0, "-q refused"); }
    { ARGV("nice", "-n", "5"); CHECK(!np(&adj, &cmd, av, ac) && cmd == ac, "-n 5 alone prints"); }

    /* help (cli_help.h contract) */
    { ARGV("nice", "-h"); CHECK(cli_help(ac, av, CLI_H_PLAIN), "nice -h"); }
    { ARGV("nice", "--help"); CHECK(cli_help(ac, av, CLI_H_PLAIN), "nice --help"); }
    { ARGV("nice", "ls", "-h"); CHECK(!cli_help(ac, av, CLI_H_PLAIN), "the command's -h is its own"); }
    { ARGV("renice", "-n", "5", "--help"); CHECK(!cli_help(ac, av, CLI_H_PLAIN), "--help after an operand"); }
    { ARGV("renice", "--help"); CHECK(cli_help(ac, av, CLI_H_PLAIN), "renice --help"); }

    /* renice */
    {
        struct renice_args a;
        { ARGV("renice", "10", "3");
          CHECK(!renice_parse(ac, av, &a) && !a.rel && a.val == 10 && a.first == 2, "renice 10 3"); }
        { ARGV("renice", "-5", "-p", "3", "4");
          CHECK(!renice_parse(ac, av, &a) && !a.rel && a.val == -5 && a.first == 3, "renice -5 -p 3 4"); }
        { ARGV("renice", "-n", "5", "-p", "3");
          CHECK(!renice_parse(ac, av, &a) && a.rel && a.val == 5 && a.first == 4, "renice -n 5 -p 3"); }
        { ARGV("renice", "-n", "-3", "7");
          CHECK(!renice_parse(ac, av, &a) && a.rel && a.val == -3 && a.first == 3, "renice -n -3 7"); }
        { ARGV("renice", "-n2", "7");
          CHECK(!renice_parse(ac, av, &a) && a.rel && a.val == 2 && a.first == 2, "renice -n2 7"); }
        { ARGV("renice", "+4", "7");
          CHECK(!renice_parse(ac, av, &a) && !a.rel && a.val == 4, "renice +4 7"); }
        { ARGV("renice", "5", "3", "-p", "4");
          CHECK(!renice_parse(ac, av, &a) && a.first == 2, "a later -p is skipped"); }
        { ARGV("renice"); CHECK(renice_parse(ac, av, &a) < 0, "bare renice"); }
        { ARGV("renice", "5"); CHECK(renice_parse(ac, av, &a) < 0, "no pid"); }
        { ARGV("renice", "5", "-p"); CHECK(renice_parse(ac, av, &a) < 0, "-p and no pid"); }
        { ARGV("renice", "-n", "5"); CHECK(renice_parse(ac, av, &a) < 0, "-n 5 and no pid"); }
        { ARGV("renice", "x", "3"); CHECK(renice_parse(ac, av, &a) < 0, "bad value"); }
        { ARGV("renice", "5", "3x"); CHECK(renice_parse(ac, av, &a) < 0, "bad pid"); }
        { ARGV("renice", "5", "-g", "3"); CHECK(renice_parse(ac, av, &a) < 0, "-g refused"); }
        { ARGV("renice", "5", "-u", "root"); CHECK(renice_parse(ac, av, &a) < 0, "-u refused"); }

        CHECK(renice_pid("1") == 1 && renice_pid("47") == 47 && renice_pid("0") < 0 &&
              renice_pid("48") < 0 && renice_pid("-3") < 0 && renice_pid("+3") < 0 &&
              renice_pid("") < 0 && renice_pid("999999999999") < 0 && renice_pid("3x") < 0,
              "pid operands 1..47");

        a.rel = 0; a.val = 30;
        CHECK(renice_target(&a, 0) == 19, "absolute clamps up");
        a.val = -30;
        CHECK(renice_target(&a, 5) == -20, "absolute clamps down");
        a.rel = 1; a.val = 5;
        CHECK(renice_target(&a, 10) == 15 && renice_target(&a, 17) == 19, "relative adds, clamps");
        a.val = -40;
        CHECK(renice_target(&a, 19) == -20, "relative -40 from 19");
    }

    printf("nice_host_test: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
