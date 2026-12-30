/* nice_core.h -- A2-1619: the argument grammar of /bin/nice and /bin/renice.
 *
 *   nice [-n N | -N | --N] [--] [command [args...]]
 *       N is an increment (default 10) added to the caller's nice before the
 *       command runs; with no command, print the caller's nice. "-N" is the
 *       historical form ("nice -5 cmd" = +5, "nice --5 cmd" = -5).
 *   renice [-n] N [-p] pid...
 *       without -n, N is the new nice (BSD); with -n, an increment (POSIX).
 *       -p only marks the operands as pids, the one kind this kernel has
 *       (no -g/-u: no process groups, and one user table).
 *
 * Pure C, no SDK: nice_host_test.c drives it on the host. Help (-h/--help)
 * is cli_help.h's, checked by the callers first.
 */
#ifndef MAUX_NICE_CORE_H
#define MAUX_NICE_CORE_H

#include <string.h>

#define NICE_ADJ_DEFAULT 10
#define NICE_LIMIT       40     /* parse bound: the kernel clamps to -20..+19 */

/* "[+-]digits" -> *out, bounded to +-NICE_LIMIT; 0 = not a number */
static __attribute__((unused)) int nice_num(const char *s, int *out)
{
    int neg = 0, v = 0;

    if (!s || !*s)
        return 0;
    if (*s == '+' || *s == '-')
        neg = *s++ == '-';
    if (!*s)
        return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return 0;
        if (v <= NICE_LIMIT)
            v = v * 10 + (*s - '0');
    }
    if (v > NICE_LIMIT)
        v = NICE_LIMIT;
    *out = neg ? -v : v;
    return 1;
}

/* the kernel's clamp, for messages and the model */
static __attribute__((unused)) int nice_clamp(int v)
{
    return v < -20 ? -20 : v > 19 ? 19 : v;
}

struct nice_args {
    int adj;        /* the increment */
    int cmd;        /* argv index of the command, or argc = none (print) */
};

/* 0 ok, -1 usage error */
static __attribute__((unused)) int nice_parse(int argc, char **argv, struct nice_args *a)
{
    int i = 1;

    a->adj = NICE_ADJ_DEFAULT;
    a->cmd = argc;
    while (i < argc) {
        const char *s = argv[i];

        if (s[0] != '-' || !s[1])
            break;
        if (!strcmp(s, "--")) {
            i++;
            break;
        }
        if (s[1] == 'n') {
            const char *v = s[2] ? s + 2 : (i + 1 < argc ? argv[++i] : 0);
            if (!nice_num(v, &a->adj))
                return -1;
        } else if (s[1] == '-' && nice_num(s + 1, &a->adj)) {
            ;                           /* --N: historical -N */
        } else if (nice_num(s + 1, &a->adj)) {
            ;                           /* -N: historical +N */
        } else {
            return -1;
        }
        i++;
    }
    a->cmd = i;
    return 0;
}

struct renice_args {
    int rel;        /* 1: -n, an increment; 0: the new nice */
    int val;
    int first;      /* argv index of the first pid operand */
};

/* 0 ok, -1 usage error. Every operand from `first` is a pid or "-p". */
static __attribute__((unused)) int renice_parse(int argc, char **argv, struct renice_args *a)
{
    int i = 1, have = 0;

    a->rel = 0;
    a->val = 0;
    a->first = argc;
    if (i < argc && !strcmp(argv[i], "-n")) {
        a->rel = 1;
        i++;
    } else if (i < argc && argv[i][0] == '-' && argv[i][1] == 'n' && argv[i][2]) {
        a->rel = 1;
        if (!nice_num(argv[i] + 2, &a->val))
            return -1;
        have = 1;
        i++;
    }
    if (!have) {
        if (i >= argc || !nice_num(argv[i], &a->val))
            return -1;
        i++;
    }
    if (i < argc && !strcmp(argv[i], "-p"))
        i++;
    if (i >= argc)
        return -1;
    a->first = i;
    for (; i < argc; i++) {
        int pid;

        if (!strcmp(argv[i], "-p"))
            continue;
        if (argv[i][0] == '-' || argv[i][0] == '+' || !nice_num(argv[i], &pid))
            return -1;
    }
    return 0;
}

/* a pid operand ("-p" skipped by the caller): plain digits, 1..47, else -1
 * (its own parser: nice_num bounds at NICE_LIMIT, below the top pids) */
static __attribute__((unused)) int renice_pid(const char *s)
{
    int pid = 0;

    if (!*s)
        return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return -1;
        pid = pid * 10 + (*s - '0');
        if (pid > 47)
            return -1;
    }
    return pid >= 1 ? pid : -1;
}

/* the new nice renice asks for */
static __attribute__((unused)) int renice_target(const struct renice_args *a, int old)
{
    return nice_clamp(a->rel ? old + a->val : a->val);
}

#endif
