/* a2mux_core.h -- pure prefix-key state machine, window bookkeeping
 * and per-window redraw tail for a2mux (A2-1550 Phase 1, A2-1575
 * Phase 2), so the whole multiplexer logic runs in host tests with no
 * PTY, poll or spawn. The guest main (a2mux.c) owns fds/pids/processes
 * and maps core window indices to them; this header owns only
 * decisions: which bytes forward to the active window, which prefix
 * commands fire, which window is active, and what background output is
 * buffered while a window is not active.
 *
 * Prefix protocol (tmux/screen style, default ^A):
 *   <prefix> c        create a window (guest spawns the shell)
 *   <prefix> n / p    next / previous window (wrapping, alive only)
 *   <prefix> 0..3     switch to window N (no-op if not alive)
 *   <prefix> w        list windows (guest renders status line)
 *   <prefix> ?        help (guest renders help text)
 *   <prefix> d        detach (Phase 2; guest drops the client, server stays)
 *   <prefix> <prefix> send one literal prefix byte to the window
 *   <prefix> <other>  swallowed (never forwarded)
 * A trailing <prefix> at end of a read chunk stays pending and
 * applies to the first byte of the next chunk. */
#ifndef MAUX_A2MUX_CORE_H
#define MAUX_A2MUX_CORE_H

#define A2MUX_MAXWIN 4          /* PTY_PAIRS bound (sdk <pty.h>) */
#define A2MUX_TAIL_SIZE 1024    /* per-window redraw tail (A2-1575) */
#define A2MUX_TITLE_MAX 16      /* per-window title, incl. NUL (A2-1600) */

/* Client geometry bounds (A2-1600): a value inside the range is used,
 * anything unset/out-of-range falls back to the 80x24 default. */
#define A2MUX_COLS_MIN 40
#define A2MUX_COLS_MAX 200
#define A2MUX_ROWS_MIN 12
#define A2MUX_ROWS_MAX 80
#define A2MUX_COLS_DEF 80
#define A2MUX_ROWS_DEF 24

static __attribute__((unused)) unsigned char a2mux_geom_cols(int v)
{
    if (v < A2MUX_COLS_MIN || v > A2MUX_COLS_MAX)
        return A2MUX_COLS_DEF;
    return (unsigned char)v;
}

static __attribute__((unused)) unsigned char a2mux_geom_rows(int v)
{
    if (v < A2MUX_ROWS_MIN || v > A2MUX_ROWS_MAX)
        return A2MUX_ROWS_DEF;
    return (unsigned char)v;
}

enum a2mux_action {
    A2MUX_ACT_NONE = 0,         /* swallowed / prefix consumed */
    A2MUX_ACT_FORWARD,          /* *arg is the byte to forward */
    A2MUX_ACT_CREATE,
    A2MUX_ACT_NEXT,
    A2MUX_ACT_PREV,
    A2MUX_ACT_SWITCH,           /* *arg is the requested index */
    A2MUX_ACT_LIST,
    A2MUX_ACT_HELP,
    A2MUX_ACT_DETACH,           /* Phase 2: leave the server running */
    A2MUX_ACT_RENAME,           /* Phase 4: edit the active window's title */
    A2MUX_ACT_KILLWIN,          /* Phase 6: kill the active window (y/N) */
    A2MUX_ACT_LASTWIN,          /* Phase 7: toggle to the last active window */
    A2MUX_ACT_PICKER            /* Phase 7: interactive window-list picker */
};

/* Per-window title edited by `^A ,` (A2-1600).  The guest owns one per
 * window; the edit is a pure state machine so the host test can drive it. */
struct a2mux_title {
    char buf[A2MUX_TITLE_MAX];
    unsigned len;
};

struct a2mux_core {
    unsigned char prefix;       /* 7-bit prefix byte (default 0x01) */
    unsigned char pending;      /* prefix seen, awaiting command */
    int active;                 /* alive index or -1 */
    int last_active;            /* previous active index or -1 (A2-1611) */
    int nwin;                   /* number of alive windows */
    unsigned char alive[A2MUX_MAXWIN];
    unsigned char activity[A2MUX_MAXWIN];   /* unseen output (A2-1611) */
};

/* Redraw tail for one window. A2-1575: keep the *most recent* bytes
 * (drop the oldest when full) rather than the oldest, so switching a
 * window in or reattaching replays the output the user just missed
 * instead of a stale prefix. A chatty background window still cannot
 * grow memory or stall the relay: push always succeeds in O(1).
 * Declare these at file scope in the guest (static), never as
 * large locals (cc65 256-byte soft-stack wall). */
struct a2mux_tail {
    unsigned char buf[A2MUX_TAIL_SIZE];
    unsigned head;              /* next write position */
    unsigned count;             /* bytes stored, <= A2MUX_TAIL_SIZE */
};

static __attribute__((unused)) void a2mux_init(struct a2mux_core *c,
                                               unsigned char prefix)
{
    int i;

    c->prefix = (unsigned char)(prefix & 0x7F);
    c->pending = 0;
    c->active = -1;
    c->last_active = -1;
    c->nwin = 0;
    for (i = 0; i < A2MUX_MAXWIN; i++) {
        c->alive[i] = 0;
        c->activity[i] = 0;
    }
}

/* Make idx active, remembering the window it replaced as last_active and
 * clearing its unseen-output flag (A2-1611). */
static __attribute__((unused)) void a2mux_activate(struct a2mux_core *c,
                                                   int idx)
{
    if (idx != c->active && c->active >= 0)
        c->last_active = c->active;
    c->active = idx;
    if (idx >= 0 && idx < A2MUX_MAXWIN)
        c->activity[idx] = 0;
}

/* Parse a -e prefix argument: "^A".."^_" control notation (^?
 * is DEL), or one plain character. Returns 0 or -1. */
static __attribute__((unused)) int a2mux_parse_prefix(const char *s,
                                                      unsigned char *out)
{
    unsigned char c;

    if (!s || !s[0] || !out)
        return -1;
    if (s[0] == '^') {
        c = (unsigned char)s[1];
        if (!c || s[2])
            return -1;
        /* ^@ .. ^_ and ^? (DEL, 0x7F) are the tmux-style spellings. */
        if (c == '?') {
            *out = 0x7F;
            return 0;
        }
        if (c < '@' || c > '_')
            return -1;
        *out = (unsigned char)(c & 0x1F);
        return 0;
    }
    if (s[1])
        return -1;
    *out = (unsigned char)(s[0] & 0x7F);
    return 0;
}

/* Register a freshly spawned window in the first free slot, make it
 * active, return its index; -1 when A2MUX_MAXWIN are alive. */
static __attribute__((unused)) int a2mux_add(struct a2mux_core *c)
{
    int i;

    for (i = 0; i < A2MUX_MAXWIN; i++) {
        if (!c->alive[i]) {
            c->alive[i] = 1;
            c->nwin++;
            a2mux_activate(c, i);
            return i;
        }
    }
    return -1;
}

/* Remove window idx (EOF / exit cleanup). Closing an inactive
 * window keeps the active window; closing the active window
 * reseats it to the next alive window at or after idx (wrapping).
 * Returns the new active index. */
static __attribute__((unused)) int a2mux_close(struct a2mux_core *c, int idx)
{
    int i, d;

    if (idx < 0 || idx >= A2MUX_MAXWIN || !c->alive[idx])
        return c->active;
    c->alive[idx] = 0;
    c->activity[idx] = 0;
    c->nwin--;
    if (idx != c->active)
        return c->active;
    if (c->nwin == 0) {
        c->active = -1;
        return -1;
    }
    for (d = 0; d < A2MUX_MAXWIN; d++) {
        i = (idx + d) % A2MUX_MAXWIN;
        if (c->alive[i]) {
            a2mux_activate(c, i);
            return i;
        }
    }
    c->active = -1;             /* unreachable while nwin > 0 */
    return -1;
}

static __attribute__((unused)) int a2mux_select(struct a2mux_core *c, int idx)
{
    if (idx < 0 || idx >= A2MUX_MAXWIN || !c->alive[idx])
        return -1;
    a2mux_activate(c, idx);
    return idx;
}

/* Shared wrap walk: step (+1/-1) from the active window to the
 * next alive one. With one window it stays put. Returns new
 * active index or -1 when no window is alive. */
static __attribute__((unused)) int a2mux_step(struct a2mux_core *c, int dir)
{
    int i, d;

    if (c->nwin == 0 || c->active < 0)
        return -1;
    for (d = 1; d <= A2MUX_MAXWIN; d++) {
        i = (c->active + dir * d) % A2MUX_MAXWIN;
        if (i < 0)
            i += A2MUX_MAXWIN;
        if (c->alive[i]) {
            a2mux_activate(c, i);
            return i;
        }
    }
    return c->active;
}

/* Feed one wire byte (masked to 7 bits here). Sets *arg for
 * FORWARD (the byte) and SWITCH (the requested index). Prefix
 * bytes themselves return NONE and arm the pending state; the
 * byte after the prefix is a command and is never forwarded
 * except that <prefix><prefix> forwards one literal prefix. */
static __attribute__((unused)) enum a2mux_action
a2mux_feed(struct a2mux_core *c, unsigned char byte, int *arg)
{
    unsigned char b = (unsigned char)(byte & 0x7F);

    if (arg)
        *arg = 0;
    if (c->pending) {
        c->pending = 0;
        if (b == c->prefix)
            return A2MUX_ACT_LASTWIN;   /* A2-1611: ^A ^A toggles last window */
        if (b == 'a') {
            if (arg)
                *arg = c->prefix;       /* A2-1611: ^A a sends a literal ^A */
            return A2MUX_ACT_FORWARD;
        }
        if (b == '"')
            return A2MUX_ACT_PICKER;
        switch (b) {
        case 'c':
            return A2MUX_ACT_CREATE;
        case 'n':
            return A2MUX_ACT_NEXT;
        case 'p':
            return A2MUX_ACT_PREV;
        case 'w':
            return A2MUX_ACT_LIST;
        case '?':
            return A2MUX_ACT_HELP;
        case 'd':
            return A2MUX_ACT_DETACH;
        case ',':
            return A2MUX_ACT_RENAME;
        case 'k':
            return A2MUX_ACT_KILLWIN;
        default:
            if (b >= '0' && b < '0' + A2MUX_MAXWIN) {
                if (arg)
                    *arg = b - '0';
                return A2MUX_ACT_SWITCH;
            }
            return A2MUX_ACT_NONE;      /* unknown command: swallow */
        }
    }
    if (b == c->prefix) {
        c->pending = 1;
        return A2MUX_ACT_NONE;
    }
    if (arg)
        *arg = b;
    return A2MUX_ACT_FORWARD;
}

/* ---- window title edit (A2-1600) ---- */

static __attribute__((unused)) void a2mux_title_set(struct a2mux_title *t,
                                                    const char *s)
{
    unsigned i = 0;

    if (s) {
        for (; s[i] && i + 1 < A2MUX_TITLE_MAX; i++)
            t->buf[i] = s[i];
    }
    t->buf[i] = 0;
    t->len = i;
}

/* Feed one byte while renaming. Returns 1 committed, -1 cancelled (title
 * reset to def), 0 still editing.  Backspace (^H/DEL) erases, a printable
 * byte appends up to A2MUX_TITLE_MAX-1, CR/LF commits, ESC cancels. */
static __attribute__((unused)) int a2mux_title_put(struct a2mux_title *t,
                                                   unsigned char c,
                                                   const char *def)
{
    if (c == '\r' || c == '\n')
        return 1;
    if (c == 0x1B) {
        a2mux_title_set(t, def);
        return -1;
    }
    if (c == 0x08 || c == 0x7F) {
        if (t->len) {
            t->len--;
            t->buf[t->len] = 0;
        }
        return 0;
    }
    if (c >= 0x20 && c < 0x7F) {
        if (t->len + 1 < A2MUX_TITLE_MAX) {
            t->buf[t->len++] = (char)c;
            t->buf[t->len] = 0;
        }
    }
    return 0;
}

static __attribute__((unused)) void a2mux_tail_clear(struct a2mux_tail *r)
{
    r->head = 0;
    r->count = 0;
}

/* Append one byte, dropping the oldest when the tail is full; always
 * stores the new byte (returns 1) so the recent output is kept. */
static __attribute__((unused)) int a2mux_tail_push(struct a2mux_tail *r,
                                                   unsigned char byte)
{
    r->buf[r->head] = byte;
    r->head = (r->head + 1) % A2MUX_TAIL_SIZE;
    if (r->count < A2MUX_TAIL_SIZE)
        r->count++;
    return 1;
}

/* Pop the oldest byte into *out; returns 1 popped, 0 empty. */
static __attribute__((unused)) int a2mux_tail_pop(struct a2mux_tail *r,
                                                  unsigned char *out)
{
    unsigned tail;

    if (r->count == 0)
        return 0;
    tail = (r->head + A2MUX_TAIL_SIZE - r->count) % A2MUX_TAIL_SIZE;
    *out = r->buf[tail];
    r->count--;
    return 1;
}

static __attribute__((unused)) unsigned
 a2mux_tail_len(const struct a2mux_tail *r)
{
    return r->count;
}

/* Copy the stored bytes oldest-first into out (up to max) without
 * consuming them, for a switch-in or reattach redraw. Returns the
 * number copied. */
static __attribute__((unused)) unsigned
a2mux_tail_replay(const struct a2mux_tail *r, unsigned char *out, unsigned max)
{
    unsigned tail, n, i;

    n = r->count < max ? r->count : max;
    if (!n)
        return 0;
    tail = (r->head + A2MUX_TAIL_SIZE - r->count) % A2MUX_TAIL_SIZE;
    for (i = 0; i < n; i++)
        out[i] = r->buf[(tail + i) % A2MUX_TAIL_SIZE];
    return n;
}

/* Read the i'th stored byte (0 = oldest) without consuming. Returns
 * 1, or 0 when i >= the stored count. Lets a caller replay a tail
 * larger than its own scratch buffer one byte at a time. */
static __attribute__((unused)) int
a2mux_tail_peek(const struct a2mux_tail *r, unsigned i, unsigned char *out)
{
    unsigned tail;

    if (i >= r->count)
        return 0;
    tail = (r->head + A2MUX_TAIL_SIZE - r->count) % A2MUX_TAIL_SIZE;
    *out = r->buf[(tail + i) % A2MUX_TAIL_SIZE];
    return 1;
}

#endif
