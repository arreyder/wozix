/* which_core.h -- PATH splitting for which (A2-1070). No SDK calls, so the
 * host tests drive the exact code the target runs. */
#ifndef WHICH_CORE_H
#define WHICH_CORE_H

#include <string.h>

#define WC_PATH_MAX 96
#define WC_DONE     0x80000000u       /* "the final empty entry was returned" */

/* Split a PATH list. *pos is the offset to resume at. Copies the next
 * directory (empty = the current directory) into dir and returns 1, or
 * returns 0 at the end of the list. A trailing colon yields one final empty
 * entry ("a:" is a, then the cwd); an empty list has no directories. */
static inline int wc_next(const char *path, unsigned *pos, char *dir, unsigned cap)
{
    unsigned start, i = 0;

    if (!path || (*pos & WC_DONE) || !path[*pos])
        return 0;
    start = *pos;
    while (path[start + i] && path[start + i] != ':') {
        if (i + 1 < cap)
            dir[i] = path[start + i];
        i++;
    }
    dir[i < cap ? i : cap - 1] = 0;
    if (path[start + i] == ':') {
        if (i > 0 && path[start + i + 1] == 0)
            *pos = start + i;           /* leave the colon for the empty entry */
        else
            *pos = (start + i + 1) |
                   ((path[start + i + 1] == 0) ? WC_DONE : 0u);
    } else {
        *pos = start + i;
    }
    return 1;
}

/* dir + '/' + name into out; -1 when it does not fit in cap bytes. */
static inline int wc_join(const char *dir, const char *name, char *out, unsigned cap)
{
    unsigned i = 0;

    if (dir[0]) {
        while (dir[i]) {
            if (i + 1 >= cap)
                return -1;
            out[i] = dir[i];
            i++;
        }
        if (out[i - 1] != '/') {
            if (i + 1 >= cap)
                return -1;
            out[i++] = '/';
        }
    }
    while (*name) {
        if (i + 1 >= cap)
            return -1;
        out[i++] = *name++;
    }
    out[i] = 0;
    return 0;
}

/* A2-1930: one stat() per candidate. The SDK access(X_OK) is itself a
 * stat() plus an owner-execute (0100) test, so "regular file, any x bit,
 * access(X_OK) == 0" reduces exactly to "regular file with 0100 set".
 * 0xF000/0x8000 are the SDK S_IFMT/S_IFREG (same values as on the host). */
static inline int wc_mode_is_command(unsigned mode)
{
    return (mode & 0xF000u) == 0x8000u && (mode & 0100u) != 0;
}

#endif /* WHICH_CORE_H */
