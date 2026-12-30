/* ed -- lean POSIX-style line editor for maux administration over serial/SSH.
 *
 * A2-1000 (P1.3 on-box admin polish). Scriptable via stdin/pipes for
 * automated config edits; no full-screen terminal needed. Core commands:
 *   a, i, c, d, p, n, s/old/new/[gp], w [file], q, Q, r [file], =
 * plus bare addresses (print), 1,$ ranges, , and ; address forms, numbers,
 * '.', '$', and +n/-n offsets. EOF ends input text blocks and the session.
 *
 * Deliberate subset limits (documented, not bugs):
 *   - s/old/new/ is a LITERAL string substitution, not POSIX regex.
 *     In the replacement, '&' expands to the matched text and '\&'
 *     is a literal '&'; use \<delim> for a literal delimiter.
 *     s//new/ reuses the last search string.
 *   - No t/m/j/G/V/x and no marker addressing.
 *   - At most ED_MAX_LINES lines of at most ED_MAX_LINE characters;
 *     longer input lines are rejected with an error, never truncated
 *     silently. Filenames in w/r commands may not contain spaces.
 *   - maux text normalization (like tac): file and stdin bytes are
 *     masked to 7 bits and CR, LF or CRLF all end lines, so guest
 *     files (high-bit, CR-terminated) and serial Enter (CR) work.
 *   - 'w file' does not change the current filename (GNU ed semantics);
 *     'r file' sets it only when no current filename is set. A w that
 *     wrote the whole buffer clears the dirty flag whatever file it
 *     went to (A2-1251); a partial-range w does not.
 *   - 'q' on a dirty buffer warns once and refuses; a second 'q' quits.
 *     'Q' quits unconditionally. EOF with unsaved changes exits 1.
 *
 * Exit status: 0 clean, 1 if any command errored (or unsaved changes
 * were abandoned), 2 on usage errors.
 *
 * Zero stdio on target (MAUX_NOSTDIO=1 -Oz, like evi): all buffers are
 * static and frames are small, so check-tool-stack.py stays at 0 over.
 *
 * Build (maux LLVM-MOS): MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Oz \
 *     -o ed.bin apps/maux/ed.c
 * Build (Linux host): gcc -O2 -Wall -Wextra -DED_HOST -o build/host/ed \
 *     apps/maux/ed.c
 */

#include "cli_help.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef ED_HOST
#include <maux.h>
#endif

#define ED_MAX_LINES 512
#define ED_MAX_LINE  250
#define ED_CMD_MAX   511
#define ED_NAME_MAX  127
#define ED_OLD_MAX   127

/* A2-1073: zero-page promotions (a2zp-advisor). The SDK crt0 zeroes .zp.bss,
 * so these keep their .bss semantics; clang-only so the host build and the
 * cc65 variant are unchanged. */
#if defined(__clang__)
#define ED_ZP __attribute__((section(".zp.bss")))
#else
#define ED_ZP
#endif

static char *lines[ED_MAX_LINES];
static ED_ZP int nlines;   /* A2-1073: 52 abs refs */
static ED_ZP int cur;      /* A2-1073: 44 refs, address never taken */
static char fname[ED_NAME_MAX + 1];
static ED_ZP int dirty;    /* A2-1073: 7 refs */
static ED_ZP int warned;   /* dirty-q warning already issued (A2-1073: 6 refs) */
static int had_error;
static int stdin_eof;

static char inbuf[256];
static int inpos;
static int inlen;
static char cmdbuf[ED_CMD_MAX + 1];
static char linebuf[ED_CMD_MAX + 1];
static char promptbuf[32];
static int prompt_on;
static char last_old[ED_OLD_MAX + 1];

/* ---- output (write()-only, no stdio) ---- */

static void out_raw(int fd, const char *s, int n)
{
    while (n > 0) {
        int w = (int)write(fd, s, n);
        if (w <= 0)
            return;
        s += w;
        n -= w;
    }
}

static void out_str(const char *s)
{
    out_raw(1, s, (int)strlen(s));
}

static void out_ch(char c)
{
    out_raw(1, &c, 1);
}

static void out_num(int v)
{
    char tmp[12];
    int n = 0;
    int neg = 0;
    unsigned int u;

    if (v < 0) {
        neg = 1;
        u = (unsigned int)(-(v + 1)) + 1u;
    } else {
        u = (unsigned int)v;
    }
    do {
        tmp[n++] = (char)('0' + (int)(u % 10u));
        u /= 10u;
    } while (u != 0);
    if (neg)
        out_ch('-');
    while (n > 0)
        out_ch(tmp[--n]);
}

static void err_msg(const char *s)
{
    had_error = 1;
    out_raw(2, "ed: ", 4);
    out_raw(2, s, (int)strlen(s));
    out_raw(2, "\n", 1);
}

/* ---- input ---- */

static int after_cr;

/* Read one line from fd 0. Terminators are '\n' and '\r' (serial Enter
 * is CR; a following '\n' is swallowed). Bytes are masked to 7 bits:
 * maux text arrives high-bit set, and admin config text is ASCII here
 * (same normalization as tac). Returns 1 if a line was produced
 * (possibly empty, possibly a final partial line at EOF), 0 only at
 * EOF with nothing read. *overflow is set when the line exceeded
 * cap-1 stored characters (rest consumed). */
static int read_line(char *dst, int cap, int *overflow)
{
    int n = 0;

    *overflow = 0;
    if (stdin_eof)
        return 0;
    for (;;) {
        char c;
        if (inpos >= inlen) {
            int r = (int)read(0, inbuf, (int)sizeof inbuf);
            if (r <= 0) {
                stdin_eof = 1;
                if (n == 0)
                    return 0;
                break;
            }
            inlen = r;
            inpos = 0;
        }
        c = (char)(inbuf[inpos++] & 0x7F);
        if (after_cr) {
            after_cr = 0;
            if (c == '\n')
                continue;
        }
        if (c == '\n' || c == '\r') {
            if (c == '\r')
                after_cr = 1;
            break;
        }
        if (n < cap - 1)
            dst[n++] = c;
        else
            *overflow = 1;
    }
    dst[n] = '\0';
    return 1;
}

/* ---- line buffer ---- */

/* Insert a copy of text (length len) at 0-based index idx (0..nlines). */
static int insert_line_at(int idx, const char *text, int len)
{
    char *copy;
    int i;

    if (nlines >= ED_MAX_LINES) {
        err_msg("too many lines");
        return -1;
    }
    copy = (char *)malloc((size_t)len + 1);
    if (!copy) {
        err_msg("out of memory");
        return -1;
    }
    memcpy(copy, text, (size_t)len);
    copy[len] = '\0';
    for (i = nlines; i > idx; --i)
        lines[i] = lines[i - 1];
    lines[idx] = copy;
    ++nlines;
    dirty = 1;
    warned = 0;
    return 0;
}

static void delete_range(int a1, int a2)
{
    int i;

    for (i = a1 - 1; i < a2; ++i)
        free(lines[i]);
    for (i = a2; i < nlines; ++i)
        lines[i - (a2 - a1 + 1)] = lines[i];
    nlines -= (a2 - a1 + 1);
    dirty = 1;
    warned = 0;
}

/* Read text lines until a lone "." (or EOF); insert starting at 0-based
 * idx. Returns the 0-based index just past the last inserted line,
 * or idx when nothing was inserted. */
static int read_text_insert(int idx)
{
    int inserted_end = idx;

    for (;;) {
        int overflow;
        int len;
        if (!read_line(linebuf, (int)sizeof linebuf, &overflow))
            break;
        if (linebuf[0] == '.' && linebuf[1] == '\0')
            break;
        len = (int)strlen(linebuf);
        if (overflow || len > ED_MAX_LINE) {
            err_msg("line too long");
            continue;
        }
        if (insert_line_at(idx, linebuf, len) == 0)
            idx = ++inserted_end;
    }
    return inserted_end;
}

static void print_line(int lno, int numbered)
{
    const char *s = lines[lno - 1];

    if (numbered) {
        out_num(lno);
        out_ch('\t');
    }
    out_str(s);
    out_ch('\n');
}

/* ---- file loading ---- */

/* Slurp a whole regular file. Returns malloc'd buffer (*out_len set)
 * or NULL on any failure. */
static char *read_entire(const char *path, int *out_len)
{
    int fd = open(path, O_RDONLY);
    char *buf = NULL;
    int cap = 0;
    int len = 0;

    if (fd < 0)
        return NULL;
    for (;;) {
        int n;
        if (len == cap) {
            int ncap = cap ? cap * 2 : 1024;
            char *nb = (char *)realloc(buf, (size_t)ncap);
            if (!nb) {
                free(buf);
                close(fd);
                return NULL;
            }
            buf = nb;
            cap = ncap;
        }
        n = (int)read(fd, buf + len, cap - len);
        if (n < 0) {
            free(buf);
            close(fd);
            return NULL;
        }
        if (n == 0)
            break;
        len += n;
    }
    close(fd);
    *out_len = len;
    return buf;
}

/* Validate then insert every line of buf after 0-based idx.
 * Returns index just past the last inserted line, or -1 on error
 * (buffer left unchanged). */
static int insert_file_lines_norm(const char *buf, int len, int idx)
{
    int i;
    int start = 0;
    int count = 0;

    for (i = 0; i < len; ++i) {
        if (buf[i] == '\n') {
            int ll = i - start;
            if (ll > 0 && buf[start + ll - 1] == '\r')
                --ll;
            if (ll > ED_MAX_LINE) {
                err_msg("line too long in file");
                return -1;
            }
            ++count;
            start = i + 1;
        }
    }
    if (start < len) {
        int ll = len - start;
        if (ll > 0 && buf[start + ll - 1] == '\r')
            --ll;
        if (ll > ED_MAX_LINE) {
            err_msg("line too long in file");
            return -1;
        }
        ++count;
    }
    if (count == 0 || nlines + count > ED_MAX_LINES) {
        if (count > 0)
            err_msg("too many lines");
        return idx;
    }
    start = 0;
    for (i = 0; i < len; ++i) {
        if (buf[i] == '\n') {
            int ll = i - start;
            if (ll > 0 && buf[start + ll - 1] == '\r')
                --ll;
            /* cannot fail: pre-validated above */
            (void)insert_line_at(idx, buf + start, ll);
            ++idx;
            start = i + 1;
        }
    }
    if (start < len) {
        int ll = len - start;
        if (ll > 0 && buf[start + ll - 1] == '\r')
            --ll;
        (void)insert_line_at(idx, buf + start, ll);
        ++idx;
    }
    return idx;
}

/* Normalize maux text (high-bit bytes, CR or CRLF endings) to plain
 * LF lines, then insert. This is the form guest files take on the
 * card; without it a whole file reads as one long line. */
static int insert_file_lines(const char *buf, int len, int idx)
{
    char *nb = (char *)malloc((size_t)len + 1);
    int i;
    int n = 0;
    int end;

    if (!nb) {
        err_msg("out of memory");
        return -1;
    }
    for (i = 0; i < len; ++i) {
        char c = (char)(buf[i] & 0x7F);
        if (c == '\r') {
            nb[n++] = '\n';
            if (i + 1 < len && (buf[i + 1] & 0x7F) == '\n')
                ++i;
        } else {
            nb[n++] = c;
        }
    }
    end = insert_file_lines_norm(nb, n, idx);
    free(nb);
    return end;
}

/* ---- addresses ---- */

/* Parse one address at *pp: [number | '.' | '$'] followed by any number
 * of (+|-)n offsets, or a bare (+|-)n meaning cur(+|-)n. On success
 * returns 1 and stores the (unvalidated) line number. */
static int parse_addr(const char **pp, int *out)
{
    const char *p = *pp;
    int v;
    int have = 0;

    if (*p >= '0' && *p <= '9') {
        v = 0;
        while (*p >= '0' && *p <= '9') {
            /* Saturate far above ED_MAX_LINES; never overflow int
             * (16-bit on target). */
            if (v <= 3000)
                v = v * 10 + (*p - '0');
            ++p;
        }
        have = 1;
    } else if (*p == '.') {
        v = cur;
        ++p;
        have = 1;
    } else if (*p == '$') {
        v = nlines;
        ++p;
        have = 1;
    } else {
        v = cur;
    }
    while (*p == '+' || *p == '-') {
        int sign = (*p == '+') ? 1 : -1;
        int off = 0;
        int any = 0;
        ++p;
        while (*p >= '0' && *p <= '9') {
            if (off <= 3000)
                off = off * 10 + (*p - '0');
            ++p;
            any = 1;
        }
        if (!any)
            off = 1;
        v += sign * off;
        have = 1;
    }
    if (!have)
        return 0;
    *pp = p;
    *out = v;
    return 1;
}

static int addr_ok(int a, int allow_zero)
{
    if (allow_zero && a == 0)
        return 1;
    return a >= 1 && a <= nlines;
}

/* Resolve a display/mutation range. has1/has2 record which addresses
 * were present; sep is ',' or ';' (0 when no separator). Defaults:
 * a single address means that line only; ',' means 1,$; ';' means .,$.
 * Returns 0 on success (a1/a2 set), -1 after reporting an error. */
static int resolve_range(int has1, int v1, int has2, int v2, char sep,
                         int *a1, int *a2)
{
    if (sep == ',') {
        *a1 = has1 ? v1 : 1;
        *a2 = has2 ? v2 : nlines;
    } else if (sep == ';') {
        *a1 = has1 ? v1 : cur;
        *a2 = has2 ? v2 : nlines;
    } else if (has2) {
        *a1 = v1;
        *a2 = v2;
    } else if (has1) {
        *a1 = v1;
        *a2 = v1;
    } else {
        *a1 = cur;
        *a2 = cur;
    }
    if (!addr_ok(*a1, 0) || !addr_ok(*a2, 0)) {
        err_msg("invalid address");
        return -1;
    }
    if (*a1 > *a2) {
        err_msg("invalid address range");
        return -1;
    }
    return 0;
}

/* Copy the remainder of a command line (the file argument for w/r):
 * skip blanks, take to end or trailing blanks. Returns length. */
static int parse_name(const char *p, char *dst, int cap)
{
    int n = 0;
    int end;

    while (*p == ' ' || *p == '\t')
        ++p;
    end = (int)strlen(p);
    while (end > 0 && (p[end - 1] == ' ' || p[end - 1] == '\t'))
        --end;
    if (end >= cap)
        return -1;
    while (n < end) {
        dst[n] = p[n];
        ++n;
    }
    dst[n] = '\0';
    return n;
}

static void copy_name(char *dst, const char *src, int cap)
{
    int i = 0;
    while (src[i] != '\0' && i < cap - 1) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

/* ---- substitution ---- */

/* Parse a delimited field (old or new text) up to an unescaped delim.
 * \<delim> and \\ collapse to the literal char; other backslashes are
 * kept verbatim. Stores into dst (NUL-terminated). Returns chars
 * stored, or -1 when the delimiter is missing / field too long. */
static int parse_field(const char **pp, char delim, char *dst, int cap)
{
    const char *p = *pp;
    int n = 0;

    while (*p != '\0' && *p != delim) {
        char c = *p;
        if (c == '\\' && (p[1] == delim || p[1] == '\\')) {
            ++p;
            c = *p;
        }
        if (n >= cap - 1)
            return -1;
        dst[n++] = c;
        ++p;
    }
    if (*p != delim)
        return -1;
    dst[n] = '\0';
    *pp = p + 1;
    return n;
}

/* Length of the replacement text for one match: '&' expands to the
 * matched text, '\&' is a literal '&', '\\' is a literal backslash. */
static int repl_len(const char *repl, int matched_len)
{
    int n = 0;
    const char *p = repl;

    while (*p != '\0') {
        if (*p == '\\' && (p[1] == '&' || p[1] == '\\')) {
            ++n;
            p += 2;
        } else if (*p == '&') {
            n += matched_len;
            ++p;
        } else {
            ++n;
            ++p;
        }
    }
    return n;
}

/* A2-1792: slen is passed in (was a strlen(s) on every call -- the
 * global-substitute counting pass alone rescans the line per match);
 * positions whose first byte differs skip the memcmp call entirely. */
static int find_sub(const char *s, int slen, const char *old, int oldlen, int from)
{
    int i;
    char c0;

    if (oldlen == 0)
        return from <= slen ? from : -1;
    c0 = old[0];
    for (i = from; i + oldlen <= slen; ++i) {
        if (s[i] == c0 &&
            (oldlen == 1 || memcmp(s + i, old, (size_t)oldlen) == 0))
            return i;
    }
    return -1;
}

/* Substitute in lines[lno-1]. Returns 1 when substituted, 0 when no
 * match, -1 on error (line left unchanged). */
static int substitute_line(int lno, const char *old, int oldlen,
                           const char *repl, int global_flag)
{
    char *line = lines[lno - 1];
    int slen = (int)strlen(line);
    int matches = 0;
    int pos;
    int rlen;
    int outlen;
    char *nb;
    int wpos = 0;
    int rpos = 0;

    rlen = repl_len(repl, oldlen);
    pos = find_sub(line, slen, old, oldlen, 0);
    if (pos < 0)
        return 0;
    ++matches;
    if (global_flag) {
        int from = pos + oldlen;
        int nxt;
        while ((nxt = find_sub(line, slen, old, oldlen, from)) >= 0) {
            ++matches;
            from = nxt + oldlen;
        }
    }
    outlen = slen - matches * oldlen + matches * rlen;
    if (outlen > ED_MAX_LINE) {
        err_msg("substituted line too long");
        return -1;
    }
    nb = (char *)malloc((size_t)outlen + 1);
    if (!nb) {
        err_msg("out of memory");
        return -1;
    }
    for (;;) {
        const char *rp = repl;
        memcpy(nb + wpos, line + rpos, (size_t)(pos - rpos));
        wpos += pos - rpos;
        while (*rp != '\0') {
            if (*rp == '\\' && (rp[1] == '&' || rp[1] == '\\')) {
                nb[wpos++] = rp[1];
                rp += 2;
            } else if (*rp == '&') {
                memcpy(nb + wpos, old, (size_t)oldlen);
                wpos += oldlen;
                ++rp;
            } else {
                nb[wpos++] = *rp++;
            }
        }
        rpos = pos + oldlen;
        if (!global_flag)
            break;
        pos = find_sub(line, slen, old, oldlen, rpos);
        if (pos < 0)
            break;
    }
    strcpy(nb + wpos, line + rpos);
    free(line);
    lines[lno - 1] = nb;
    return 1;
}

/* Write lines a1..a2 of path. Returns bytes written or -1. */
static int write_range(const char *path, int a1, int a2)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int total = 0;
    int i;

    if (fd < 0) {
        err_msg("cannot create file");
        return -1;
    }
    for (i = a1; i <= a2; ++i) {
        const char *s = lines[i - 1];
        int n = (int)strlen(s);
        out_raw(fd, s, n);
        out_raw(fd, "\n", 1);
        total += n + 1;
    }
    if (close(fd) != 0) {
        err_msg("write failed");
        return -1;
    }
    return total;
}

/* ---- main command loop ---- */

static void free_all(void)
{
    int i;
    for (i = 0; i < nlines; ++i)
        free(lines[i]);
    nlines = 0;
}

static int usage(void)
{
    {
        const char *s = "usage: ed [-s] [-p [prompt]] [--] [file]\n";
        out_raw(2, s, (int)strlen(s));
    }
    return 2;
}

int main(int argc, char *argv[])
{
    int ai;
    int quit = 0;
    int eof_dirty = 0;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }

    prompt_on = 0;
    promptbuf[0] = '\0';
    fname[0] = '\0';
    ai = 1;
    while (ai < argc) {
        const char *a = argv[ai];
        if (a[0] != '-' || a[1] == '\0')
            break;
        if (strcmp(a, "--") == 0) {
            ++ai;
            break;
        }
        if (strcmp(a, "-s") == 0) {
            prompt_on = -1; /* suppressed even on a tty */
            ++ai;
        } else if (strcmp(a, "-p") == 0) {
            prompt_on = 1;
            copy_name(promptbuf, "* ", (int)sizeof promptbuf);
            ++ai;
            if (ai < argc && argv[ai][0] != '-') {
                /* -p takes the next argument as the prompt string
                 * only when another operand follows it. */
                if (ai + 1 < argc) {
                    copy_name(promptbuf, argv[ai], (int)sizeof promptbuf);
                    ++ai;
                }
            }
        } else if (a[1] == 'p') {
            prompt_on = 1;
            copy_name(promptbuf, a + 2, (int)sizeof promptbuf);
            ++ai;
        } else {
            return usage();
        }
    }
    if (argc - ai > 1)
        return usage();
    if (prompt_on == 0)
        prompt_on = isatty(0) ? 1 : 0;
    if (prompt_on == 1 && promptbuf[0] == '\0')
        copy_name(promptbuf, "* ", (int)sizeof promptbuf);
    if (ai < argc)
        copy_name(fname, argv[ai], (int)sizeof fname);

    /* Initial load: a missing file means an empty buffer (creation). */
    if (fname[0] != '\0') {
        int len = 0;
        char *buf = read_entire(fname, &len);
        if (buf) {
            int end = insert_file_lines(buf, len, 0);
            free(buf);
            if (end < 0) {
                free_all();
                return 1;
            }
            dirty = 0;
            warned = 0;
            cur = nlines;
            out_num(len);
            out_ch('\n');
        }
    }

    while (!quit) {
        const char *p;
        int has1 = 0, has2 = 0, v1 = 0, v2 = 0;
        int a1 = 0, a2 = 0;
        char sep = 0;
        char cmd;
        int overflow;

        if (prompt_on == 1 && isatty(0))
            out_str(promptbuf);
        if (!read_line(cmdbuf, (int)sizeof cmdbuf, &overflow)) {
            if (dirty) {
                eof_dirty = 1;
                out_raw(2, "ed: warning: unsaved changes\n", 29);
            }
            break;
        }
        if (overflow) {
            err_msg("command too long");
            continue;
        }
        p = cmdbuf;
        while (*p == ' ' || *p == '\t')
            ++p;
        if (*p == '\0') {
            /* Empty line: advance dot and print it (POSIX). */
            if (nlines == 0) {
                err_msg("empty buffer");
            } else if (cur < nlines) {
                ++cur;
                print_line(cur, 0);
            } else {
                err_msg("invalid address");
            }
            continue;
        }
        has1 = parse_addr(&p, &v1);
        if (*p == ',' || *p == ';') {
            sep = *p;
            ++p;
            has2 = parse_addr(&p, &v2);
        }
        cmd = *p;
        if (cmd != '\0')
            ++p;

        /* Commands that take no argument reject trailing junk. */
        if (cmd == 'p' || cmd == 'n' || cmd == 'd' || cmd == '=' ||
            cmd == 'q' || cmd == 'Q') {
            const char *t = p;
            while (*t == ' ' || *t == '\t')
                ++t;
            if (*t != '\0') {
                err_msg("trailing characters");
                continue;
            }
        }

        switch (cmd) {
        case '\0': /* bare address: print the range */
            if (resolve_range(has1, v1, has2, v2, sep, &a1, &a2) == 0) {
                int ln;
                for (ln = a1; ln <= a2; ++ln)
                    print_line(ln, 0);
                cur = a2;
            }
            break;
        case '=': {
            int v = has1 ? v1 : cur;
            if (!addr_ok(v, 0))
                err_msg("invalid address");
            else {
                out_num(v);
                out_ch('\n');
                cur = v;
            }
            break;
        }
        case 'p':
        case 'n':
            if (resolve_range(has1, v1, has2, v2, sep, &a1, &a2) == 0) {
                int ln;
                for (ln = a1; ln <= a2; ++ln)
                    print_line(ln, cmd == 'n');
                cur = a2;
            }
            break;
        case 'a': {
            int at = has1 ? v1 : cur;
            int end;
            if (sep != 0 || !addr_ok(at, 1)) {
                err_msg("invalid address");
                break;
            }
            end = read_text_insert(at);
            cur = end > 0 ? end : at;
            if (nlines > 0 && cur > nlines)
                cur = nlines;
            break;
        }
        case 'i': {
            int at = has1 ? v1 : cur;
            int idx;
            int end;
            if (sep != 0) {
                err_msg("invalid address");
                break;
            }
            if (nlines == 0) {
                if (at != 0 && at != 1) {
                    err_msg("invalid address");
                    break;
                }
                idx = 0;
            } else {
                if (!addr_ok(at, 0)) {
                    err_msg("invalid address");
                    break;
                }
                idx = at - 1;
            }
            end = read_text_insert(idx);
            cur = end > idx ? end : (nlines > 0 ? at : end);
            if (cur > nlines)
                cur = nlines;
            break;
        }
        case 'c': {
            int end;
            if (resolve_range(has1, v1, has2, v2, sep, &a1, &a2) != 0)
                break;
            delete_range(a1, a2);
            end = read_text_insert(a1 - 1);
            cur = end;
            if (cur > nlines)
                cur = nlines;
            break;
        }
        case 'd':
            if (resolve_range(has1, v1, has2, v2, sep, &a1, &a2) == 0) {
                delete_range(a1, a2);
                cur = nlines == 0 ? 0 : (a1 <= nlines ? a1 : nlines);
            }
            break;
        case 's': {
            static char old[ED_OLD_MAX + 1];
            static char repl[ED_CMD_MAX + 1];
            char delim;
            int oldlen;
            int global_flag = 0;
            int print_flag = 0;
            int ln;
            int last_sub = 0;

            if (nlines == 0) {
                err_msg("empty buffer");
                break;
            }
            if (*p == '\0' || *p == '\n') {
                err_msg("missing substitute delimiter");
                break;
            }
            delim = *p++;
            if (parse_field(&p, delim, old, (int)sizeof old) < 0 ||
                parse_field(&p, delim, repl, (int)sizeof repl) < 0) {
                err_msg("missing substitute delimiter");
                break;
            }
            while (*p == 'g' || *p == 'p') {
                if (*p == 'g')
                    global_flag = 1;
                else
                    print_flag = 1;
                ++p;
            }
            if (*p != '\0') {
                err_msg("unknown substitute flag");
                break;
            }
            if (old[0] == '\0') {
                if (last_old[0] == '\0') {
                    err_msg("no previous substitute");
                    break;
                }
            } else {
                copy_name(last_old, old, (int)sizeof last_old);
            }
            oldlen = (int)strlen(last_old);
            /* A range for s is a single line by default; an explicit
             * range substitutes in each line of it. */
            if (resolve_range(has1, v1, has2, v2, sep, &a1, &a2) != 0)
                break;
            for (ln = a1; ln <= a2; ++ln) {
                int r = substitute_line(ln, last_old, oldlen, repl,
                                        global_flag);
                if (r > 0) {
                    last_sub = ln;
                    if (print_flag)
                        print_line(ln, 0);
                }
            }
            if (last_sub > 0) {
                cur = last_sub;
                dirty = 1;
                warned = 0;
            } else if (!had_error) {
                err_msg("no match");
            }
            break;
        }
        case 'w': {
            char target[ED_NAME_MAX + 1];
            int tlen = parse_name(p, target, (int)sizeof target);
            int total;

            if (tlen < 0) {
                err_msg("file name too long");
                break;
            }
            if (tlen == 0) {
                if (fname[0] == '\0') {
                    err_msg("no current file");
                    break;
                }
                copy_name(target, fname, (int)sizeof target);
            }
            /* Default address for w is the whole buffer. */
            if (!has1 && !has2 && sep == 0) {
                a1 = 1;
                a2 = nlines;
            } else if (resolve_range(has1, v1, has2, v2, sep,
                                     &a1, &a2) != 0) {
                break;
            }
            if (nlines == 0) {
                total = write_range(target, 1, 0);
            } else {
                total = write_range(target, a1, a2);
            }
            if (total >= 0) {
                out_num(total);
                out_ch('\n');
                /* A w that wrote the WHOLE buffer saves it, whatever
                 * file it went to (GNU/POSIX ed: the q warning is
                 * about changes since a full-buffer w, not about the
                 * remembered name). A2-1251: on real silicon
                 * `w <file>` with no current filename left the buffer
                 * dirty and `q` still warned. A partial range
                 * (`1,2w <file>`) leaves it dirty, as before. */
                if (a1 == 1 && a2 == nlines)
                    dirty = 0;
            }
            break;
        }
        case 'r': {
            char target[ED_NAME_MAX + 1];
            int tlen = parse_name(p, target, (int)sizeof target);
            int at = has1 ? v1 : cur;
            int len = 0;
            char *buf;
            int end;

            if (sep != 0 || !addr_ok(at, 1)) {
                err_msg("invalid address");
                break;
            }
            if (tlen < 0) {
                err_msg("file name too long");
                break;
            }
            if (tlen == 0) {
                if (fname[0] == '\0') {
                    err_msg("no file to read");
                    break;
                }
                copy_name(target, fname, (int)sizeof target);
            }
            buf = read_entire(target, &len);
            if (!buf) {
                err_msg("cannot read file");
                break;
            }
            end = insert_file_lines(buf, len, at);
            free(buf);
            if (end >= 0) {
                if (fname[0] == '\0')
                    copy_name(fname, target, (int)sizeof fname);
                if (end > at)
                    cur = end;
                out_num(len);
                out_ch('\n');
            }
            break;
        }
        case 'q':
            if (dirty && !warned) {
                warned = 1;
                had_error = 1;
                out_raw(2, "ed: warning: buffer unsaved; q again to quit\n",
                        45);
                break;
            }
            quit = 1;
            break;
        case 'Q':
            quit = 1;
            break;
        default:
            err_msg("unknown command");
            break;
        }
    }

    free_all();
    if (eof_dirty)
        had_error = 1;
    return had_error ? 1 : 0;
}



