/* cli_help.h -- the A2-1546 help contract for the shipped /bin tools.
 *
 * Every tool that parses options answers -h and --help by printing its usage
 * and exiting 0. Tools that reserve -h for a standard Unix flag (df/du/ls/lsx
 * human-readable, rgrep no-filename, chown no-dereference) and getty, whose
 * -h is watch-carrier, pass CLI_H_RESERVED_H and answer --help only.
 *
 * The scan stops at the first operand or at --, so an operand that happens to
 * be named "-h" is not help (options come first, as everywhere else).
 *
 * Pure C, no SDK: cli_help_host_test.c drives the same predicates on the host.
 */
#ifndef MAUX_CLI_HELP_H
#define MAUX_CLI_HELP_H

#include <string.h>

#define CLI_H_PLAIN     0
#define CLI_H_RESERVED_H 1      /* -h belongs to the tool; --help is help */

/* A2-1556: the shared helper is static in a header, so include sites that
 * compile it without a caller (the -D*_TEST_MAIN host-test TUs) would trip
 * -Wunused-function; a2mux_core.h sets the same precedent.  The attribute
 * has no codegen effect.  A2-1870: cc65 does not parse GNU attributes, so
 * the C89 compiler gets the plain declaration. */
#if defined(__CC65__)
#define CLI_HELP_UNUSED
#else
#define CLI_HELP_UNUSED __attribute__((unused))
#endif
static CLI_HELP_UNUSED int cli_help(int argc, char **argv, int reserved_h)
{
    int i;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-')
            break;
        if (strcmp(a, "--") == 0)
            break;
        if (strcmp(a, "--help") == 0)
            return 1;
        if (!reserved_h && strcmp(a, "-h") == 0)
            return 1;
    }
    return 0;
}

#endif
