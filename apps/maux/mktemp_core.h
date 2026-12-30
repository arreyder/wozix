/* mktemp_core.h -- pure-C template expansion and collision retry (A2-655).
 *
 * No SDK calls, so the host tests drive the exact code the target runs,
 * including the retry loop (the create step is a function pointer the test
 * stubs). mk_expand implements the POSIX rule: the LAST run of at least six
 * X's is replaced.
 */
#ifndef MKTEMP_CORE_H
#define MKTEMP_CORE_H

#include <string.h>

#define MK_MIN_X       6
#define MK_NAME_LEN    6
#define MK_DEFAULT_TMPL "/tmp/tmp.XXXXXX"
#define MK_MAX_PATH    96
#define MK_ATTEMPTS    128
#define MK_ALPHABET    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"
#define MK_ALPHABET_LEN 62

/* A deterministic 6-character name from a seed and a per-attempt salt: an
 * LCG mixes them, so consecutive attempts differ without any RNG API. */
static inline void mk_name(char *out, unsigned long seed, unsigned long salt)
{
    unsigned long s = seed ^ (salt * 0x9E3779B9UL) ^ 0x2545F491UL;
    int i;

    for (i = 0; i < MK_NAME_LEN; i++) {
        s = s * 1103515245UL + 12345UL;
        out[i] = MK_ALPHABET[(s >> 16) % MK_ALPHABET_LEN];
    }
    out[MK_NAME_LEN] = '\0';
}

/* Replace the last run of >= 6 X's with name (cycling name for longer runs).
 * Returns the stored length, or -1 when there is no such run or the result
 * does not fit in cap-1 bytes (a truncated path is a failure, not a name). */
static inline int mk_expand(const char *tmpl, const char *name, char *out, unsigned int cap)
{
    unsigned int n, i, run = 0, start = 0, best_start = 0, best_run = 0;
    unsigned int at = 0, k = 0;

    if (!out || cap == 0)
        return -1;
    n = (unsigned int)strlen(tmpl);
    for (i = 0; i < n; i++) {
        if (tmpl[i] == 'X') {
            if (run == 0)
                start = i;
            run++;
        } else {
            if (run >= MK_MIN_X) {
                best_start = start;
                best_run = run;
            }
            run = 0;
        }
    }
    if (run >= MK_MIN_X) {
        best_start = start;
        best_run = run;
    }
    if (best_run == 0) {
        out[0] = '\0';
        return -1;
    }
    for (i = 0; i < n; i++) {
        if (at + 1 >= cap) {
            out[0] = '\0';
            return -1;
        }
        if (i >= best_start && i < best_start + best_run) {
            out[at++] = name[k % MK_NAME_LEN];
            k++;
        } else {
            out[at++] = tmpl[i];
        }
    }
    out[at] = '\0';
    return (int)at;
}

/* Creates one candidate: 0 on success, non-zero when the name is taken. */
typedef int (*mk_create)(void *ctx, const char *path);

/* Try up to `attempts` names. Returns 1 and leaves the created path in out,
 * or 0 (with out cleared) when every attempt collided. */
static inline int mk_try(mk_create make, void *ctx, const char *tmpl, unsigned long seed,
                         unsigned int attempts, char *out, unsigned int cap)
{
    char name[MK_NAME_LEN + 1];
    unsigned long salt = 0;
    unsigned int a;

    for (a = 0; a < attempts; a++) {
        mk_name(name, seed, salt++);
        if (mk_expand(tmpl, name, out, cap) < 0)
            return 0;
        if (make(ctx, out) == 0)
            return 1;
    }
    out[0] = '\0';
    return 0;
}

#endif /* MKTEMP_CORE_H */
