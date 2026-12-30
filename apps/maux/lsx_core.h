/* lsx_core.h -- pure-C core for lsx(1), the POSIX-style ls (A2-704).
 * No I/O: the CLI stats entries and formats lines through tinyfmt.
 *
 * Field honesty (see the A2-704 report for the full stat() table):
 * st_ino is 0 from the SDK on both ProDOS and (via GFI) Minix, and
 * st_mtime is 0 when no date exists, so the formatters render those as
 * '?' / dashes instead of inventing values.
 */
#ifndef LSX_CORE_H
#define LSX_CORE_H

#include <string.h>
#include "color_gate.h"

#define LSX_MAX_ENTRIES 256                 /* A2-894: was 128; /bin has 168+ */
#define LSX_NAME_CAP    32                  /* Minix names are ≤30 chars */
#define LSX_MAX_DEPTH   4
#define LSX_IDTAB_MAX   32                  /* users/groups we can name-cache */
#define LSX_MAX_COLS    64                  /* A2-1841: widest layout we lay out */
#define LSX_MAX_WIDTH   255                 /* A2-1841: $COLUMNS clamp (16-bit-safe) */

struct lsx_opts {
    int long_fmt;                           /* -l */
    int all;                                /* -a */
    int inode;                              /* -i */
    int numeric;                            /* -n: numeric uid/gid */
    int dir_only;                           /* -d */
    int recursive;                          /* -R */
    int one_per_line;                       /* -1 (the console default too) */
    int multi_col;                          /* -C (A2-1841: also the tty default) */
    int color_mode;                         /* A2-1470: COLOR_AUTO/ALWAYS/NEVER */
};

/* A2-1841: one renderable cell for the multi-column layout.  `name` is
 * the display text (a listing name or an operand path), `kind` the color
 * class (0 file, 1 dir, 2 symlink, 3 exec, LX_KIND_UNKNOWN = not derivable
 * from the dirent), `ino` the stat inode for -i, and `w` the cell's
 * display width in characters -- ANSI SGR escapes are never counted. */
#define LX_KIND_UNKNOWN 4
struct lx_cell {
    const char *name;
    unsigned long ino;
    unsigned char kind;
    unsigned char w;
};

/* Parse [-lani−dR1]... [--] [path...]. *first = first operand index. */
int lsx_parse(int argc, char **argv, struct lsx_opts *out, int *first)
{
    int i = 1;
    if (!out || !first)
        return -1;
    out->long_fmt = 0;
    out->all = 0;
    out->inode = 0;
    out->numeric = 0;
    out->dir_only = 0;
    out->recursive = 0;
    out->one_per_line = 0;
    out->multi_col = 0;
    out->color_mode = COLOR_AUTO;
    while (i < argc) {
        const char *a = argv[i];
        int j;
        if (a[0] == '-' && a[1] == '-' && a[2] == '\0') {
            i++;
            break;
        }
        if (!strncmp(a, "--color", 7) &&
            (a[7] == '\0' || a[7] == '=')) {
            int m = color_gate_parse(a[7] == '=' ? a + 8 : (const char *)0);
            if (m < 0)
                return -1;
            out->color_mode = m;
            i++;
            continue;
        }
        if (!(a[0] == '-' && a[1] && a[1] != '-'))
            break;
        for (j = 1; a[j]; j++) {
            switch (a[j]) {
            case 'l': out->long_fmt = 1; break;
            case 'a': out->all = 1; break;
            case 'i': out->inode = 1; break;
            case 'n': out->numeric = 1; out->long_fmt = 1; break;  /* POSIX: -n implies -l */
            case 'd': out->dir_only = 1; break;
            case 'R': out->recursive = 1; break;
            /* -1 and -C are order-dependent: the last one wins, like the
             * reference (A2-1841). */
            case '1': out->one_per_line = 1; out->multi_col = 0; break;
            case 'C': out->multi_col = 1; out->one_per_line = 0; break;
            default: return -1;
            }
        }
        i++;
    }
    *first = i;
    return 0;
}

/* A2-1470: SGR prefix for an entry kind (0=file,1=dir,2=symlink,
 * 3=executable) when color is on; "" when off.  A2-1569: unused in host
 * test TUs that include this header without a caller (a2mux_core.h sets
 * the same precedent); the attribute has no codegen effect. */
static __attribute__((unused)) const char *lsx_color_escape(int kind, int on)
{
    if (!on)
        return "";
    switch (kind) {
    case 1: return "\033[1;34m";   /* directory: bold blue */
    case 2: return "\033[36m";     /* symlink: cyan */
    case 3: return "\033[1;32m";   /* executable: bold green */
    default: return "";
    }
}
#define LSX_COLOR_RESET "\033[0m"

/* "drwxr-sr-t" style 10-char mode string + NUL. out must hold 11 bytes. */
void lsx_perm_string(unsigned mode, char out[11])
{
    static const char rwx[] = "rwxrwxrwx";
    unsigned t = mode & 0170000u;
    int i;
    out[0] = (t == 0040000u) ? 'd' : (t == 0120000u) ? 'l' :
             (t == 0060000u) ? 'b' : (t == 0020000u) ? 'c' :
             (t == 0010000u) ? 'p' : '-';
    for (i = 0; i < 9; i++)
        out[1 + i] = (mode & (0400u >> i)) ? rwx[i] : '-';
    if (mode & 04000u)
        out[3] = (mode & 0100u) ? 's' : 'S';
    if (mode & 02000u)
        out[6] = (mode & 0010u) ? 's' : 'S';
    if (mode & 01000u)
        out[9] = (mode & 0001u) ? 't' : 'T';
    out[10] = '\0';
}

static void lsx_put2(char *p, unsigned v)
{
    p[0] = (char)('0' + (int)((v / 10u) % 10u));
    p[1] = (char)('0' + (int)(v % 10u));
}

/* A2-4194: succinct 12-char POSIX date for -l.  A valid mtime within
 * ~180 days past of `now` (and not in the future) renders "Mon DD HH:MM";
 * older/future mtime (or clock unavailable, now <= 0) renders
 * "Mon DD  YYYY"; t == 0 (no date carried through stat/GFI) renders 12
 * dashes.  `off` is seconds east of UTC; `t` and `now` are UTC epoch
 * seconds.  Civil-from-days algorithm (Hinnant), floor-divided pre-1970. */
void lsx_format_date_off(long t, long off, long now, char out[13])
{
#ifdef LSX_USE_LC
#define LSX_LC_RO __attribute__((section(".lc.rodata")))
#else
#define LSX_LC_RO
#endif
    static const char mons[] LSX_LC_RO =
        "JanFebMarAprMayJunJulAugSepOctNovDec";
    long lt, days, secs, z, era, doe, yoe, y, doy, mp, d, m;
    unsigned hh, mm;
    char *p = out;
    int i, recent = 0;

    if (t == 0) {
        for (i = 0; i < 12; i++)
            out[i] = '-';
        out[12] = '\0';
        return;
    }
    if (now > 0 && t > 0 && t <= now && t >= now - 15552000L)
        recent = 1;
    lt = t + off;
    days = lt / 86400L;
    secs = lt % 86400L;
    if (secs < 0) {
        secs += 86400L;
        days--;
    }
    hh = (unsigned)(secs / 3600);
    mm = (unsigned)((secs % 3600) / 60);
    z = days + 719468L;
    era = (z >= 0 ? z : z - 146096L) / 146097L;
    doe = z - era * 146097L;                                /* [0, 146096] */
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);          /* [0, 365] */
    mp = (5 * doy + 2) / 153;                               /* [0, 11] */
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += (m <= 2);
    i = (int)(m - 1) * 3;
    p[0] = mons[i];
    p[1] = mons[i + 1];
    p[2] = mons[i + 2];
    p[3] = ' ';
    if (d < 10) {
        p[4] = ' ';
        p[5] = (char)('0' + (int)d);
    } else {
        lsx_put2(p + 4, (unsigned)d);
    }
    if (recent) {
        p[6] = ' ';
        lsx_put2(p + 7, hh);
        p[9] = ':';
        lsx_put2(p + 10, mm);
    } else {
        p[6] = ' ';
        p[7] = ' ';
        lsx_put2(p + 8, (unsigned)((y / 100) % 100));
        lsx_put2(p + 10, (unsigned)(y % 100));
    }
    out[12] = '\0';
}

/* UTC decomposition (off 0) with an explicit current time. */
void lsx_format_date(long t, long now, char out[13])
{
    lsx_format_date_off(t, 0, now, out);
}

/* Bounded insertion sort by bytewise name order (names are short; the
 * cap is enforced by the CLI and counted here). */
void lsx_sort_names(char names[][LSX_NAME_CAP], int n)
{
    int i, j;
    if (!names || n < 2)
        return;
    if (n > LSX_MAX_ENTRIES)
        n = LSX_MAX_ENTRIES;
    for (i = 1; i < n; i++) {
        char tmp[LSX_NAME_CAP];
        memcpy(tmp, names[i], LSX_NAME_CAP);
        j = i - 1;
        while (j >= 0 && strcmp(names[j], tmp) > 0) {
            memcpy(names[j + 1], names[j], LSX_NAME_CAP);
            j--;
        }
        memcpy(names[j + 1], tmp, LSX_NAME_CAP);
    }
}

int lsx_depth_ok(int depth)
{
    return depth >= 0 && depth < LSX_MAX_DEPTH;
}

/* Collect one name into a listing, enforcing LSX_MAX_ENTRIES. Returns 1 when
 * the name was stored, 0 when the listing is already full (the caller reports
 * the truncation). Split out of the CLI so the cap is host-testable (A2-894). */
int lsx_add_name(char names[][LSX_NAME_CAP], int *count, const char *name)
{
    int k = 0;
    if (!names || !count || !name)
        return 0;
    if (*count >= LSX_MAX_ENTRIES)
        return 0;
    while (name[k] && k < LSX_NAME_CAP - 1) {
        names[*count][k] = name[k];
        k++;
    }
    names[*count][k] = '\0';
    (*count)++;
    return 1;
}

/* A2-1841: $COLUMNS -> a usable layout width.  Strict decimal digits
 * only; unset, empty, non-numeric, zero and absurd values return the
 * fallback (GNU ls prints a diagnostic and falls back too), and values
 * past LSX_MAX_WIDTH clamp so the 16-bit layout arithmetic cannot
 * overflow. */
int lsx_parse_width(const char *s, int fallback)
{
    unsigned long v = 0;
    int i, digits = 0;
    if (!s || !*s)
        return fallback;
    for (i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9')
            return fallback;
        v = v * 10UL + (unsigned long)(s[i] - '0');
        digits = 1;
        if (v > 100000UL)
            return fallback;
    }
    if (!digits || v == 0)
        return fallback;
    if (v > (unsigned long)LSX_MAX_WIDTH)
        v = (unsigned long)LSX_MAX_WIDTH;
    return (int)v;
}

/* A2-1841: column-major layout (fill down, then across) matching the
 * reference `ls -C`.  Searches one row at a time upward -- the fewest
 * rows (most columns) whose padded total fits `width` wins, so the
 * chosen column count is ceil(n/rows) and no column is ever empty.
 * colw[] receives each column's display width; cells[i].w is the cell's
 * display width with ANSI escapes excluded.  Returns the column count
 * (>= 1).  All arithmetic stays in 16-bit range: cols <= LSX_MAX_COLS,
 * rows <= LSX_MAX_ENTRIES, and the running total is bounded by
 * LSX_MAX_COLS * (LSX_MAX_WIDTH + 2). */
int lsx_cols(const struct lx_cell *cells, int n, int width,
             unsigned char *colw, int cap)
{
    int cols, rows, c, i;
    if (n <= 0 || cap <= 0 || !cells || !colw)
        return 1;
    if (width < 1)
        width = 1;
    if (width > LSX_MAX_WIDTH)
        width = LSX_MAX_WIDTH;
    if (n < cap)
        cap = n;                            /* never more columns than cells */
    /* Largest column count first, rows = ceil(n/cols) for that grid (the
     * reference ls -C shape: a trailing column may be short or, for some
     * counts, empty).  The first grid whose padded total fits wins. */
    for (cols = cap; cols >= 2; cols--) {
        rows = (n + cols - 1) / cols;
        {
            int total = 0, ok = 1;
            for (c = 0; c < cols && ok; c++) {
                int lo = c * rows, hi = lo + rows, w = 0;
                if (hi > n)
                    hi = n;
                for (i = lo; i < hi; i++)
                    if (cells[i].w > w)
                        w = cells[i].w;
                total += w;
                if (c + 1 < cols)
                    total += 2;
                if (total > width)
                    ok = 0;
                else
                    colw[c] = (unsigned char)w;
            }
            if (ok)
                return cols;
        }
    }
    colw[0] = 0;                            /* single column: no padding */
    return 1;
}

/* A2-2026: sort cells by bytewise name order with binary insertion over
 * an 8-bit index array, then apply the permutation in place.  The old
 * insertion sort shifted the whole struct lx_cell for every out-of-order
 * entry (6.1K memcpy moves on /bin); this keeps index moves byte-sized,
 * does O(n log n) strcmp() calls, and moves each cell at most once per
 * permutation cycle.  The A2-894 entry cap is already enforced by the
 * collector. */
static unsigned char lx_sort_idx[LSX_MAX_ENTRIES];

void lsx_sort_cells(struct lx_cell *cells, int n)
{
    int i, j, lo, hi, mid;
    unsigned char key;
    if (!cells || n < 2)
        return;
    if (n > LSX_MAX_ENTRIES)
        n = LSX_MAX_ENTRIES;
    for (i = 0; i < n; i++)
        lx_sort_idx[i] = (unsigned char)i;
    for (i = 1; i < n; i++) {
        key = lx_sort_idx[i];
        lo = 0;
        hi = i;
        while (lo < hi) {
            mid = (lo + hi) >> 1;
            if (strcmp(cells[lx_sort_idx[mid]].name,
                       cells[key].name) <= 0)
                lo = mid + 1;
            else
                hi = mid;
        }
        for (j = i; j > lo; j--)
            lx_sort_idx[j] = lx_sort_idx[j - 1];
        lx_sort_idx[lo] = key;
    }
    for (i = 0; i < n; i++) {
        int from;
        struct lx_cell tmp;
        if (lx_sort_idx[i] == (unsigned char)i)
            continue;
        tmp = cells[i];
        j = i;
        for (;;) {
            from = lx_sort_idx[j];
            lx_sort_idx[j] = (unsigned char)j;
            if (from == i) {
                cells[j] = tmp;
                break;
            }
            cells[j] = cells[from];
            j = from;
        }
    }
}

/* ---- uid/gid name cache (A2-894) ----------------------------------------
 * lsx -l used to call the SDK's getpwuid/getgrgid for every entry, so a
 * 168-entry /bin re-walked /etc/passwd and /etc/group 168 times each. The CLI
 * slurps each file once into a buffer and parses it once into this table;
 * entries after that are a short linear scan. A missing file sets loaded=1
 * with n=0, so a lookup miss is never retried either. */
struct lsx_idtab {
    int n;
    int loaded;
    unsigned ids[LSX_IDTAB_MAX];
    char names[LSX_IDTAB_MAX][LSX_NAME_CAP];
};

void lsx_idtab_init(struct lsx_idtab *t)
{
    if (!t)
        return;
    t->n = 0;
    t->loaded = 0;
}

/* Parse "name:passwd:id:..." lines (passwd or group form; only fields 0 and 2
 * are read). Extra entries past LSX_IDTAB_MAX and malformed lines are dropped
 * quietly -- a table miss just falls back to the numeric id. */
void lsx_idtab_load(struct lsx_idtab *t, const char *text, int len)
{
    int i = 0;
    if (!t)
        return;
    t->n = 0;
    t->loaded = 1;
    if (!text || len <= 0)
        return;
    while (i < len) {
        int eol = i, f, fs = i, fl = 0, idfs = -1, idfl = 0;
        unsigned long v = 0;
        int digits = 0, ok = 1, k;
        while (eol < len && text[eol] != '\n')
            eol++;
        for (f = 0; f <= 2; f++) {
            int s = fs;
            while (s < eol && text[s] != ':')
                s++;
            if (f == 0)
                fl = s - fs;
            else if (f == 2) {
                idfs = fs;
                idfl = s - fs;
            }
            fs = s + 1;
        }
        if (idfs >= 0 && fl > 0 && text[i] != '#' && t->n < LSX_IDTAB_MAX) {
            for (k = 0; k < idfl; k++) {
                char c = text[idfs + k];
                if (c < '0' || c > '9') {
                    ok = 0;
                    break;
                }
                v = v * 10UL + (unsigned long)(c - '0');
                digits = 1;
            }
            if (ok && digits) {
                int n = fl < LSX_NAME_CAP - 1 ? fl : LSX_NAME_CAP - 1;
                for (k = 0; k < n; k++)
                    t->names[t->n][k] = text[i + k];
                t->names[t->n][n] = '\0';
                t->ids[t->n] = (unsigned)v;
                t->n++;
            }
        }
        i = eol + 1;
    }
}

/* The cached name for id, or NULL when the table has none. */
static __attribute__((unused, always_inline)) inline const char *lsx_idtab_get(const struct lsx_idtab *t, unsigned long id)
{
    int i;
    if (!t || !t->loaded)
        return (const char *)0;
    for (i = 0; i < t->n; i++)
        if ((unsigned long)t->ids[i] == id)
            return t->names[i];
    return (const char *)0;
}

/* Reverse lookup: find the name whose id field (field 2) equals id.
 * Used for uid->name (passwd) and gid->name (group). Returns 0 and a
 * NUL-terminated name, or -1 when absent (caller falls back to numeric). */
int lsx_name_for_id(const char *text, int len, unsigned long id,
                    char *out, int cap)
{
    int i = 0;
    if (!text || !out || cap < 2 || len <= 0)
        return -1;
    while (i < len) {
        int eol = i, f, fs = i, fl = 0, idfs = -1, idfl = 0;
        unsigned long v = 0;
        int digits = 0, ok = 1;
        while (eol < len && text[eol] != '\n')
            eol++;
        /* walk fields 0..2 of this line */
        for (f = 0; f <= 2; f++) {
            int s = fs;
            while (s < eol && text[s] != ':')
                s++;
            if (f == 0) {
                fl = s - fs;
            } else if (f == 2) {
                idfs = fs;
                idfl = s - fs;
            }
            fs = s + 1;
        }
        if (idfs >= 0 && fl > 0 && text[i] != '#') {
            int k;
            for (k = 0; k < idfl; k++) {
                char c = text[idfs + k];
                if (c < '0' || c > '9') { ok = 0; break; }
                v = v * 10UL + (unsigned long)(c - '0');
                digits = 1;
            }
            if (ok && digits && v == id) {
                int n = fl < cap - 1 ? fl : cap - 1;
                int k2;
                for (k2 = 0; k2 < n; k2++)
                    out[k2] = text[i + k2];
                out[n] = '\0';
                return 0;
            }
        }
        i = eol + 1;
    }
    return -1;
}

#endif /* LSX_CORE_H */
