/* bc host test: drives the real bc_run() (A2-649).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -DBC_TEST_MAIN
 *       apps/maux/bc_host_test.c apps/maux/bc.c -o bc_host_test
 *
 * Each case feeds stdin text to bc_run and compares stdout byte-for-byte.
 * Diagnostics go to stderr (not captured); error cases assert exit code
 * and that stdout is empty or partial as documented.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "host_tmpdir.h"           /* A2-1698 */

int bc_run(int argc, char *argv[]);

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

static char *run_stdin(const char *input, int *rc)
{
    char tmpl[512];
    int fd;
    FILE *cap;
    snprintf(tmpl, sizeof tmpl, "%s/bc-test-XXXXXX", host_tmpdir());
    fd = mkstemp(tmpl);
    cap = tmpfile();
    int saved, r;
    long len;
    char *out;

    if (fd < 0) {
        printf("FAIL: mkstemp\n");
        exit(1);
    }
    if (write(fd, input, strlen(input)) != (ssize_t)strlen(input)) {
        printf("FAIL: write input\n");
        exit(1);
    }
    close(fd);
    if (freopen(tmpl, "r", stdin) == 0) {
        printf("FAIL: freopen stdin\n");
        exit(1);
    }
    if (!cap) {
        printf("FAIL: tmpfile\n");
        exit(1);
    }
    fflush(stdout);
    saved = dup(1);
    if (saved < 0 || dup2(fileno(cap), 1) < 0) {
        printf("FAIL: stdout redirect\n");
        exit(1);
    }
    {
        char *argv[] = { "bc" };
        r = bc_run(1, argv);
    }
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    if (fseek(cap, 0, SEEK_END) != 0) {
        printf("FAIL: capture seek\n");
        exit(1);
    }
    len = ftell(cap);
    rewind(cap);
    out = malloc((size_t)len + 1u);
    if (!out) {
        printf("FAIL: capture alloc\n");
        exit(1);
    }
    if (len > 0 && fread(out, 1, (size_t)len, cap) != (size_t)len) {
        printf("FAIL: capture read\n");
        exit(1);
    }
    out[len] = '\0';
    fclose(cap);
    remove(tmpl);
    if (rc)
        *rc = r;
    return out;
}

static void t(const char *what, const char *input, const char *want,
              int wantrc)
{
    char *got;
    int rc = -1;

    got = run_stdin(input, &rc);
    if (rc != wantrc) {
        printf("FAIL: %s (rc %d, want %d)\n", what, rc, wantrc);
        ++checks;
        ++fails;
    } else if (wantrc == 0 && strcmp(got, want) != 0) {
        printf("FAIL: %s\n--- got ---\n%s--- want ---\n%s---\n", what, got,
               want);
        ++checks;
        ++fails;
    } else {
        check(1, what);
    }
    free(got);
}

int main(void)
{
    /* Arithmetic, precedence, parentheses, unary minus. */
    t("add mul precedence", "1 + 2 * 3\n", "7\n", 0);
    t("parens", "(1 + 2) * 3\n", "9\n", 0);
    t("unary minus", "-5 + 2\n", "-3\n", 0);
    t("double negation", "--5\n", "5\n", 0);
    t("divide truncates", "7 / 2\n", "3\n", 0);
    t("modulo", "7 % 3\n", "1\n", 0);
    t("power", "2 ^ 10\n", "1024\n", 0);
    t("power right assoc", "2 ^ 3 ^ 2\n", "512\n", 0);
    t("power zero", "5 ^ 0\n", "1\n", 0);
    t("nested", "((2 + 3) * (4 - 1)) / 5\n", "3\n", 0);

    /* Scale. */
    t("scale division", "scale = 4\n1 / 3\n", "0.3333\n", 0);
    t("scale literal padding", "scale = 2\n1.5\n", "1.5\n", 0);
    t("scale rvalue", "scale = 3\nscale\n", "3\n", 0);
    t("scale zero division", "scale = 0\n7 / 2\n", "3\n", 0);

    /* Variables and statements. */
    t("assign silent", "a = 5\n", "", 0);
    t("var use", "a = 5\na * 2\n", "10\n", 0);
    t("var case", "z = 7\nz\n", "7\n", 0);
    t("semicolons", "a = 3; b = 4; a * b\n", "12\n", 0);
    t("scale persists", "scale = 2\n1 / 4\n2 / 4\n", "0.25\n0.50\n", 0);

    /* Bases. */
    t("hex input", "ibase = 16\nFF\n", "255\n", 0);
    t("hex output", "obase = 16\n255\n", "ff\n", 0);
    t("binary math", "ibase = 2\n1010 + 11\n", "13\n", 0);
    t("binary output", "obase = 2\n13\n", "1101\n", 0);
    t("hex fraction", "scale = 2\nibase = 16\nFF.8\n", "255.5\n", 0);
    t("ibase rvalue", "ibase = 16\nibase\n", "16\n", 0);
    t("bad base low", "ibase = 1\n", "", 0);
    t("bad base high", "obase = 17\n", "", 0);
    t("bad digit for base", "ibase = 2\n12\n", "", 0);
    t("fractional scale rejected", "scale = 2.5\n", "", 0);

    /* Errors: diagnostics on stderr, rc stays 0, statement skipped. */
    t("div by zero", "1 / 0\n2 + 2\n", "4\n", 0);
    t("mod by zero", "1 % 0\n", "", 0);
    t("syntax error skips", "1 +\n2 + 2\n", "4\n", 0);
    t("bad exponent", "2 ^ -1\n", "", 0);
    t("frac exponent", "2 ^ 1.5\n", "", 0);
    t("non-integer mod", "scale = 1\n5.5 % 2\n", "", 0);
    t("overflow add", "2147483647 + 1\n", "", 0);
    t("overflow literal", "99999999999\n", "", 0);
    t("missing paren", "(1 + 2\n", "", 0);
    t("deep nesting ok", "((((((((((((1))))))))))))\n", "1\n", 0);
    t("too deep rejected", "(((((((((((((1)))))))))))))\n", "", 0);
    t("empty input", "", "", 0);

    printf("bc_host_test: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
