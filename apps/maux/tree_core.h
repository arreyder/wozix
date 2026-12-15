/* tree_core.h -- ASCII tree prefixes for tree (A2-1070). No SDK calls.
 *
 * Depth 1 is a direct child of the root. anc[0..depth-2] holds each
 * ancestor's "last" flag (1 = that ancestor was its parent's last child, so
 * its descendants draw spaces, not a bar). The entry itself draws "`-- "
 * when it is the last child, "|-- " otherwise.
 */
#ifndef TREE_CORE_H
#define TREE_CORE_H

#define TR_MAX_DEPTH 8
#define TR_MAX_PATH  96

/* 0 and a NUL-terminated prefix in out, or -1 when it does not fit. */
static inline int tr_prefix(char *out, unsigned cap, const unsigned char *anc,
                            int depth, int last)
{
    static const char *bar = "|   ";
    static const char *gap = "    ";
    unsigned n = 0;
    int i, j;

    if (depth < 1 || cap < 5)
        return -1;
    for (i = 0; i < depth - 1; i++) {
        const char *seg = anc[i] ? gap : bar;

        for (j = 0; j < 4; j++) {
            if (n + 1 >= cap)
                return -1;
            out[n++] = seg[j];
        }
    }
    {
        const char *seg = last ? "`-- " : "|-- ";

        for (j = 0; j < 4; j++) {
            if (n + 1 >= cap)
                return -1;
            out[n++] = seg[j];
        }
    }
    out[n] = 0;
    return 0;
}

#endif /* TREE_CORE_H */
