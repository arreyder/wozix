/* tui_diff.h -- dirty-row cache for interactive 80x24 TUIs (A2-1082).
 *
 * Pure ISO C, no I/O: the caller formats each screen row into a NUL-terminated
 * line, asks tui_diff_take() whether that row differs from what was last
 * emitted at the same screen position, and emits only changed rows (with an
 * absolute cursor move). Unchanged rows emit 0 bytes. A geometry change
 * (row0/col0) invalidates the whole cache. Rows at or beyond
 * TUI_DIFF_MAXROWS are outside the cache contract: take() always reports
 * them changed and the caller must not rely on suppression there.
 *
 * The struct is ~1.9 KiB of BSS; tools that use it must keep it static.
 * Header-only and static inline, like tinyfmt.h: a non-caller pays 0 B.
 *
 * Output semantics: suppressing an unchanged row is invisible because the
 * terminal cell content is identical. Callers that historically emitted a
 * trailing newline per row switch to CUP + row + ESC[K per changed row,
 * which leaves the same visible cells.
 */
#ifndef MAUX_TUI_DIFF_H
#define MAUX_TUI_DIFF_H

#include <string.h>

#define TUI_DIFF_MAXROWS 24
#define TUI_DIFF_MAXCOLS 80

typedef struct {
    char rows[TUI_DIFF_MAXROWS][TUI_DIFF_MAXCOLS + 1];
    unsigned char valid[TUI_DIFF_MAXROWS];
    int active;
    int row0;
    int col0;
    int prev_rows;              /* row count of the previous frame */
} tui_diff_t;

static void tui_diff_reset(tui_diff_t *d)
{
    memset(d->valid, 0, sizeof d->valid);
    d->active = 0;
    d->prev_rows = 0;
}

/* Begin a frame at screen origin (row0, col0). A moved origin (sysmon
 * burn-in drift, less geometry change) invalidates every cached row. */
static void tui_diff_begin(tui_diff_t *d, int row0, int col0)
{
    if (!d->active || d->row0 != row0 || d->col0 != col0) {
        memset(d->valid, 0, sizeof d->valid);
        d->active = 1;
        d->row0 = row0;
        d->col0 = col0;
        d->prev_rows = 0;
    }
}

/* Offer row r (0-based screen row offset from row0) with formatted content
 * line[0..]. Returns 1 when the caller must emit this row (first frame,
 * geometry change, or content differs), 0 when the terminal already shows
 * exactly this row. On a miss the new content is cached. Content past
 * TUI_DIFF_MAXCOLS is truncated for both compare and cache, matching what
 * an 80-column caller emits. */
static int tui_diff_take(tui_diff_t *d, int r, const char *line)
{
    char buf[TUI_DIFF_MAXCOLS + 1];
    size_t n = 0;

    if (r < 0 || r >= TUI_DIFF_MAXROWS)
        return 1;
    while (line[n] && n < TUI_DIFF_MAXCOLS) {
        buf[n] = line[n];
        n++;
    }
    buf[n] = '\0';
    /* The cache starts zeroed (static), so an invalid row can still compare
     * equal to an empty line; valid[] is the authority, not the bytes. */
    if (d->valid[r] && strcmp(d->rows[r], buf) == 0)
        return 0;
    memcpy(d->rows[r], buf, n + 1);
    d->valid[r] = 1;
    return 1;
}

/* End a frame that showed nrows rows. Returns the previous frame's row
 * count so the caller can blank rows in [nrows, prev) that shrank away;
 * then records nrows for the next frame. */
static int tui_diff_end(tui_diff_t *d, int nrows)
{
    int prev = d->prev_rows;
    d->prev_rows = nrows;
    return prev;
}

#endif /* MAUX_TUI_DIFF_H */
