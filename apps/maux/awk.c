/* awk -- compact POSIX-subset AWK for maux (65C02, LLVM-MOS).
 *   awk [-F fs] [-v var=val]... [-f progfile | 'program'] [file | var=val]...
 *
 * Design (sized for a 64K 8-bit machine): a one-pass recursive-descent
 * compiler emits byte code for a small stack VM. Records are split into
 * fields lazily (only when $n/NF is used); regex literals are compiled once;
 * dynamic regexes go through a 4-entry cache.
 *
 * Supported: BEGIN/END, expression and /regex/ patterns, range patterns
 * (p1, p2); $0..$n (read/assign, $0 and NF rebuild), NR NF FNR FS OFS ORS
 * FILENAME RSTART RLENGTH SUBSEP; scalars and associative arrays (a[i,j],
 * (k in a), (i,j) in a, delete a[k], delete a); if/else, while, do/while,
 * for(;;), for (k in a), break, continue, next, exit [n]; print/printf with
 * > >> | redirection; all POSIX operators incl. ?: ^ ~ !~ in && || ++ --
 * and op=; built-ins length substr index split sub gsub match sprintf
 * tolower toupper int system close.
 *
 * Intentional deviations (docs/unix-tools.md): numbers are 32-bit signed
 * integers (no floating point: 7/2 == 3, %f/%e/%g print integers); no
 * user-defined functions; no getline; records/printf pieces are limited to
 * 511 bytes; at most 64 fields per record. */

/* A2-1569: _GNU_SOURCE must precede every system header (the help header
 * includes <string.h>). */
#if !defined(__mos__) && !defined(__CC65__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif
#include "cli_help.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__mos__) || defined(__CC65__)
#include <maux.h>
#else
#include "../../scripts/spawn-host/shim.h"
#endif
#ifdef AWK_USE_LC
#define LC_FN __attribute__((section(".lc.text"), noinline))
#else
#define LC_FN
#endif

#define RECMAX 384
#define MAXF   48
#define STK    40
#define MAXSYM 96
#define MAXC   96
#define MAXRX  16
#define MAXR   24
#define MAXOUT 4
#define NONE   0xFFFFu

typedef unsigned char u8;

/* ---------------------------------------------------------------- values */
enum { VNUM = 0, VSTR = 1, VSTRNUM = 2, VRE = 3 };
typedef struct { char *s; long n; u8 t; } Val;

static char outbuf[256];
static unsigned outlen;

static void out_flush(void)
{
    if (outlen) {
        unsigned off = 0;
        while (off < outlen) {
            int w = write(1, outbuf + off, outlen - off);
            if (w <= 0)
                break;
            off += (unsigned)w;
        }
        outlen = 0;
    }
}

static void fd_write_all(int fd, const char *p, unsigned n)
{
    if (fd == 1) {
        while (n) {
            unsigned room = sizeof outbuf - outlen;
            unsigned k = n < room ? n : room;
            memcpy(outbuf + outlen, p, k);
            outlen += k;
            p += k;
            n -= k;
            if (outlen == sizeof outbuf)
                out_flush();
        }
        return;
    }
    while (n) {
        int w = write(fd, p, n);
        if (w <= 0)
            break;
        p += w;
        n -= (unsigned)w;
    }
}

static void fd_puts(int fd, const char *p) { fd_write_all(fd, p, (unsigned)strlen(p)); }

static void die(const char *m)
{
    out_flush();
    fd_puts(2, "awk: ");
    fd_puts(2, m);
    fd_write_all(2, "\n", 1);
    _exit(2);
}

static char *xmalloc(unsigned n)
{
    char *p = malloc(n ? n : 1);
    if (!p)
        die("out of memory");
    return p;
}

static void *xgrow(void *old, unsigned oldn, unsigned newn)
{
    void *p = xmalloc(newn);
    if (old && oldn)
        memcpy(p, old, oldn);
    free(old);
    return p;
}

static char *xstrndup(const char *s, unsigned n)
{
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

static inline void vfree(Val *v)
{
    if (v->s) {
        free(v->s);
        v->s = 0;
    }
}

/* integer prefix of a string, as awk's string->number conversion */
static long str2num(const char *s)
{
    long v = 0;
    u8 neg = 0;
    if (!s)
        return 0;
    while (*s == ' ' || *s == '\t' || *s == '\n')
        ++s;
    if (*s == '-' || *s == '+')
        neg = (*s++ == '-');
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

/* POSIX "numeric string": optional blanks, sign, digits[.digits], blanks */
static u8 looksnum(const char *s)
{
    u8 d = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n')
        ++s;
    if (*s == '-' || *s == '+')
        ++s;
    while (*s >= '0' && *s <= '9')
        ++s, d = 1;
    if (*s == '.')
        for (++s; *s >= '0' && *s <= '9'; ++s)
            d = 1;
    while (*s == ' ' || *s == '\t' || *s == '\n')
        ++s;
    return d && !*s;
}

static char nbuf[2][12];
static u8 nbsel;

static const char *ltoa_(long v)
{
    char *b = nbuf[nbsel ^= 1];
    char *p = b + 11;
    unsigned long u = v < 0 ? 0UL - (unsigned long)v : (unsigned long)v;
    *p = 0;
    do {
        *--p = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    if (v < 0)
        *--p = '-';
    return p;
}

static long tonum(const Val *v)
{
    if (v->t == VNUM || v->t == VSTRNUM)
        return v->n;
    return str2num(v->s);
}

static const char *tostr(const Val *v)
{
    if (v->t == VNUM)
        return ltoa_(v->n);
    return v->s ? v->s : "";
}

static u8 truthy(const Val *v)
{
    if (v->t == VNUM || v->t == VSTRNUM)
        return v->n != 0;
    return v->s && *v->s;
}

static void setnum(Val *v, long n)
{
    vfree(v);
    v->t = VNUM;
    v->n = n;
}

/* take ownership of s as a plain string */
static void setstr(Val *v, char *s)
{
    vfree(v);
    v->s = s;
    v->t = VSTR;
}

/* copy text from input (fields, -v, split): numeric strings compare as numbers */
static void setinput(Val *v, const char *s)
{
    vfree(v);
    v->s = xstrdup(s);
    if (looksnum(s)) {
        v->t = VSTRNUM;
        v->n = str2num(s);
    } else
        v->t = VSTR;
}

static void vcopy(Val *d, const Val *s)
{
    d->t = s->t;
    d->n = s->n;
    d->s = s->s ? xstrdup(s->s) : 0;
}

/* ------------------------------------------------------- symbols, arrays */
typedef struct Elem { struct Elem *next; char *key; Val v; } Elem;
typedef struct { Elem *b[16]; } Arr;

enum { V_NR, V_NF, V_FNR, V_FS, V_OFS, V_ORS, V_FILENAME, V_RSTART, V_RLENGTH, V_SUBSEP, V_NPRE };
static const char *const prenames[V_NPRE] = {
    "NR", "NF", "FNR", "FS", "OFS", "ORS", "FILENAME", "RSTART", "RLENGTH", "SUBSEP"
};

static char *symname[MAXSYM];
static Val gv[MAXSYM];
static Arr *garr[MAXSYM];
static u8 nsym;

static u8 intern(const char *s, unsigned n)
{
    u8 i;
    for (i = 0; i < nsym; ++i)
        if (!strncmp(symname[i], s, n) && !symname[i][n])
            return i;
    if (nsym >= MAXSYM)
        die("too many variables");
    symname[nsym] = xstrndup(s, n);
    gv[nsym].t = VSTRNUM;               /* uninitialized: "" and 0 */
    return nsym++;
}

static u8 hash(const char *k)
{
    u8 h = 0;
    while (*k)
        h = (u8)(h * 31 + (u8)*k++);
    return h & 15;
}

static Elem *lookup(u8 a, const char *k, u8 create)
{
    Arr *ar = garr[a];
    Elem *e;
    u8 h = hash(k);
    if (!ar) {
        if (!create)
            return 0;
        ar = garr[a] = (Arr *)xmalloc(sizeof(Arr));
        memset(ar, 0, sizeof(Arr));
    }
    for (e = ar->b[h]; e; e = e->next)
        if (!strcmp(e->key, k))
            return e;
    if (!create)
        return 0;
    e = (Elem *)xmalloc(sizeof(Elem));
    e->key = xstrdup(k);
    e->v.s = 0;
    e->v.n = 0;
    e->v.t = VSTRNUM;
    e->next = ar->b[h];
    ar->b[h] = e;
    return e;
}

static void delelem(u8 a, const char *k)
{
    Arr *ar = garr[a];
    Elem **pp, *e;
    if (!ar)
        return;
    for (pp = &ar->b[hash(k)]; (e = *pp) != 0; pp = &e->next)
        if (!strcmp(e->key, k)) {
            *pp = e->next;
            free(e->key);
            vfree(&e->v);
            free(e);
            return;
        }
}

static void delall(u8 a)
{
    Arr *ar = garr[a];
    Elem *e, *n;
    u8 i;
    if (!ar)
        return;
    for (i = 0; i < 16; ++i) {
        for (e = ar->b[i]; e; e = n) {
            n = e->next;
            free(e->key);
            vfree(&e->v);
            free(e);
        }
        ar->b[i] = 0;
    }
}

/* ------------------------------------------------------------ regexes */
/* Compact ERE engine: ^ $ . * + ? [a-z] [^...] (a|b) escapes */
typedef struct { int rm_so, rm_eo; } regmatch_t;
#define REG_NOTBOL 1
static char *rxl[MAXRX];
static u8 nrx;

static const char *valre(const Val *v)
{
    return v->t == VRE ? rxl[v->n] : tostr(v);
}

static const char *re_skip_atom(const char *p, const char *pe)
{
    if (p >= pe) return p;
    if (*p == '\\') return p + (p + 1 < pe ? 2 : 1);
    if (*p == '[') {
        ++p;
        if (p < pe && *p == '^') ++p;
        if (p < pe && *p == ']') ++p;
        while (p < pe && *p != ']') {
            if (*p == '\\' && p + 1 < pe) p += 2;
            else ++p;
        }
        return p < pe ? p + 1 : pe;
    }
    if (*p == '(') {
        u8 d = 1;
        ++p;
        while (p < pe && d) {
            if (*p == '\\' && p + 1 < pe) { p += 2; continue; }
            if (*p == '[') { p = re_skip_atom(p, pe); continue; }
            if (*p == '(') ++d;
            else if (*p == ')') --d;
            ++p;
        }
        return p;
    }
    return p + 1;
}

static u8 re_match_class(const char *p, const char *pe, char ch)
{
    u8 neg = 0, hit = 0;
    ++p;
    if (p < pe && *p == '^') { neg = 1; ++p; }
    if (p < pe && *p == ']') { if (ch == ']') hit = 1; ++p; }
    while (p < pe && *p != ']') {
        char c1 = *p++;
        if (c1 == '\\' && p < pe) c1 = *p++;
        if (p + 1 < pe && *p == '-' && p[1] != ']') {
            char c2;
            ++p;
            c2 = *p++;
            if (c2 == '\\' && p < pe) c2 = *p++;
            if ((u8)ch >= (u8)c1 && (u8)ch <= (u8)c2) hit = 1;
        } else if (ch == c1) {
            hit = 1;
        }
    }
    return neg ? !hit : hit;
}

static u8 re_match_one(const char *p, const char *pe, char ch)
{
    if (!ch) return 0;
    if (*p == '.') return ch != '\n';
    if (*p == '[') return re_match_class(p, pe, ch);
    if (*p == '\\' && p + 1 < pe) {
        char e = p[1];
        if (e == 't') return ch == '\t';
        if (e == 'n') return ch == '\n';
        if (e == 'd') return isdigit((u8)ch) != 0;
        if (e == 's') return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
        if (e == 'w') return isalnum((u8)ch) != 0 || ch == '_';
        return ch == e;
    }
    return ch == *p;
}

static const char *re_here(const char *p, const char *pe, const char *s,
                           const char *bol, u8 fl);

static const char *re_branch(const char *p, const char *pe, const char *s,
                             const char *bol, u8 fl)
{
    const char *ap, *q, *rest;
    u8 qch;
    while (p < pe) {
        if (*p == '^') {
            if (s != bol || (fl & REG_NOTBOL)) return 0;
            ++p;
            continue;
        }
        if (*p == '$') {
            if (*s) return 0;
            ++p;
            continue;
        }
        ap = re_skip_atom(p, pe);
        qch = (ap < pe && (*ap == '*' || *ap == '+' || *ap == '?')) ? (u8)*ap : 0;
        rest = qch ? ap + 1 : ap;

        if (*p == '(') {
            const char *ge = (ap > p && ap[-1] == ')') ? ap - 1 : ap;
            if (!qch) {
                /* Group without quantifier: find longest match of inner that allows rest */
                /* Simple case: try inner then rest */
                q = re_here(p + 1, ge, s, bol, fl);
                if (!q) return 0;
                s = q;
                p = rest;
                continue;
            }
            if (qch == '?') {
                q = re_here(p + 1, ge, s, bol, fl);
                if (q) {
                    const char *r = re_branch(rest, pe, q, bol, fl);
                    if (r) return r;
                }
                return re_branch(rest, pe, s, bol, fl);
            }
            /* '+' or '*' on group */
            {
                const char *pos[32];
                u8 cnt = 0;
                const char *cur = s;
                pos[cnt++] = cur;
                while (cnt < 32) {
                    q = re_here(p + 1, ge, cur, bol, fl);
                    if (!q || q == cur) break;
                    cur = q;
                    pos[cnt++] = cur;
                }
                {
                    int k;
                    for (k = cnt - 1; k >= (qch == '+' ? 1 : 0); --k) {
                        const char *r = re_branch(rest, pe, pos[k], bol, fl);
                        if (r) return r;
                    }
                }
                return 0;
            }
        }

        if (!qch) {
            if (!re_match_one(p, ap, *s)) return 0;
            ++s;
            p = rest;
            continue;
        }
        if (qch == '?') {
            if (re_match_one(p, ap, *s)) {
                const char *r = re_branch(rest, pe, s + 1, bol, fl);
                if (r) return r;
            }
            return re_branch(rest, pe, s, bol, fl);
        }
        /* '*' or '+' on single-char atom: greedy with backtrack */
        {
            const char *end = s;
            while (re_match_one(p, ap, *end))
                ++end;
            while (end >= s + (qch == '+' ? 1 : 0)) {
                const char *r = re_branch(rest, pe, end, bol, fl);
                if (r) return r;
                if (end == s) break;
                --end;
            }
            return 0;
        }
    }
    return s;
}

static const char *re_here(const char *p, const char *pe, const char *s,
                           const char *bol, u8 fl)
{
    const char *bs = p, *best = 0;
    u8 depth = 0;
    for (;;) {
        const char *q = bs;
        while (q < pe) {
            if (*q == '\\' && q + 1 < pe) { q += 2; continue; }
            if (*q == '[') { q = re_skip_atom(q, pe); continue; }
            if (*q == '(') ++depth;
            else if (*q == ')' && depth) --depth;
            else if (*q == '|' && !depth) break;
            ++q;
        }
        {
            const char *r = re_branch(bs, q, s, bol, fl);
            if (r && (!best || r > best))
                best = r;
        }
        if (q >= pe) break;
        bs = q + 1;
    }
    return best;
}

static int re_exec(const char *pat, const char *s, regmatch_t *m, u8 fl)
{
    const char *pe = pat + strlen(pat), *p;
    for (p = s; ; ++p) {
        const char *end = re_here(pat, pe, p, s, fl);
        if (end) {
            if (m) {
                m->rm_so = (int)(p - s);
                m->rm_eo = (int)(end - s);
            }
            return 0;
        }
        if (!*p) break;
    }
    return 1;
}

/* ------------------------------------------------------------- records */
static char rec[RECMAX], fbuf[RECMAX], nb[RECMAX];
static char *fld[MAXF + 1];
static unsigned foff[MAXF + 1];
static u8 nf, split_ok;
static char empty[1];

static u8 dosplit(char *p, const char *fs, char **out, u8 max)
{
    u8 n = 0;
    regmatch_t m;
    if (fs[0] == ' ' && !fs[1]) {
        for (;;) {
            while (*p == ' ' || *p == '\t' || *p == '\n')
                ++p;
            if (!*p || n >= max)
                break;
            out[n++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\n')
                ++p;
            if (!*p)
                break;
            *p++ = 0;
        }
    } else if (!*p) {
        /* empty record: no fields */
    } else if (!fs[1]) {
        for (;;) {
            out[n++] = p;
            while (*p && *p != fs[0])
                ++p;
            if (!*p || n >= max)
                break;
            *p++ = 0;
        }
    } else {
        for (;;) {
            out[n++] = p;
            if (n >= max || re_exec(fs, p, &m, 0) || m.rm_eo == m.rm_so)
                break;
            p[m.rm_so] = 0;
            p += m.rm_eo;
        }
    }
    return n;
}

static void ensure_split(void)
{
    if (split_ok)
        return;
    strcpy(fbuf, rec);
    nf = dosplit(fbuf, tostr(&gv[V_FS]), fld + 1, MAXF);
    setnum(&gv[V_NF], nf);
    split_ok = 1;
}

static void setrec(const char *s)
{
    unsigned l = strlen(s);
    if (l >= RECMAX)
        l = RECMAX - 1;
    memcpy(rec, s, l);
    rec[l] = 0;
    split_ok = 0;
}

/* Rebuild $0 from the fields (OFS-joined) after $idx = nv or NF = n. */
static void rebuild(u8 idx, const char *nv)
{
    const char *ofs = tostr(&gv[V_OFS]);
    unsigned p = 0, r = 0, l, ol = strlen(ofs);
    u8 i;
    if (idx > MAXF)
        die("field index too large");
    for (i = nf + 1; i <= idx; ++i)
        fld[i] = empty;
    if (idx > nf)
        nf = idx;
    for (i = 1; i <= nf; ++i) {
        const char *s = i == idx ? nv : fld[i];
        l = strlen(s);
        if (p + l >= RECMAX)
            l = p < RECMAX - 1 ? RECMAX - 1 - p : 0;
        memcpy(nb + p, s, l);
        nb[p + l] = 0;
        foff[i] = p;
        if (p + l < RECMAX - 1)
            p += l + 1;
    }
    for (i = 1; i <= nf; ++i) {
        if (i > 1 && r + ol < RECMAX) {
            memcpy(rec + r, ofs, ol);
            r += ol;
        }
        l = strlen(nb + foff[i]);
        if (r + l >= RECMAX)
            l = RECMAX - 1 - r;
        memcpy(rec + r, nb + foff[i], l);
        r += l;
    }
    rec[r] = 0;
    memcpy(fbuf, nb, p ? p : 1);
    for (i = 1; i <= nf; ++i)
        fld[i] = fbuf + foff[i];
    setnum(&gv[V_NF], nf);
}

static void setfield(long i, const char *s)
{
    if (i < 0)
        die("negative field index");
    if (i == 0) {
        setrec(s);
        return;
    }
    ensure_split();
    rebuild((u8)(i > MAXF ? MAXF + 1 : i), s);
}

static const char *getfield(long i)
{
    if (i < 0)
        die("negative field index");
    if (i == 0)
        return rec;
    ensure_split();
    return i > nf ? "" : fld[i];
}

static void setnf(long n)
{
    ensure_split();
    if (n < 0 || n > MAXF)
        die("bad NF value");
    if (n < nf)
        nf = (u8)n;
    rebuild((u8)n, n && n <= nf ? fld[n] : "");
}

/* --------------------------------------------------------------- lexer */
enum {
    T_EOF, T_NL, T_SEMI, T_LBRACE, T_RBRACE, T_LPAREN, T_RPAREN, T_LBRACK,
    T_RBRACK, T_COMMA, T_DOLLAR, T_QMARK, T_COLON, T_PIPE,
    T_PLUS, T_MINUS, T_STAR, T_SLASH, T_MOD, T_POW, T_NOT, T_INC, T_DEC,
    T_ASSIGN, T_ADDEQ, T_SUBEQ, T_MULEQ, T_DIVEQ, T_MODEQ, T_POWEQ,
    T_EQ, T_NE, T_LT, T_LE, T_GT, T_GE, T_APPEND, T_AND, T_OR, T_MATCH, T_NMATCH,
    T_NAME, T_NUM, T_STR, T_ERE,
    T_BEGIN, T_END, T_IF, T_ELSE, T_WHILE, T_DO, T_FOR, T_IN, T_BREAK,
    T_CONTINUE, T_NEXT, T_EXIT, T_DELETE, T_PRINT, T_PRINTF, T_GETLINE, T_FUNCTION
};

static const char *const kwname[] = {
    "BEGIN", "END", "if", "else", "while", "do", "for", "in", "break",
    "continue", "next", "exit", "delete", "print", "printf", "getline", "function"
};

/* two-character operators, in order; then their token codes */
static const char ops2[] = "+=-=*=/=%=^===!=<=>=>>&&||!~++--";
static const u8 ops2t[] = {
    T_ADDEQ, T_SUBEQ, T_MULEQ, T_DIVEQ, T_MODEQ, T_POWEQ, T_EQ, T_NE, T_LE,
    T_GE, T_APPEND, T_AND, T_OR, T_NMATCH, T_INC, T_DEC
};
static const char ops1[] = ";{}()[],$?:|+-*/%^!=<>~";
static const u8 ops1t[] = {
    T_SEMI, T_LBRACE, T_RBRACE, T_LPAREN, T_RPAREN, T_LBRACK, T_RBRACK,
    T_COMMA, T_DOLLAR, T_QMARK, T_COLON, T_PIPE, T_PLUS, T_MINUS, T_STAR,
    T_SLASH, T_MOD, T_POW, T_NOT, T_ASSIGN, T_LT, T_GT, T_MATCH
};

static char *src;
typedef struct { unsigned lp, tks, tkl; u8 tk, prev; } Lex;
static Lex L;

static LC_FN void next(void)
{
    char c;
    const char *q;
    u8 i;
    for (;;) {
        c = src[L.lp];
        if (c == ' ' || c == '\t' || c == '\r')
            ++L.lp;
        else if (c == '\\' && src[L.lp + 1] == '\n')
            L.lp += 2;
        else if (c == '#')
            while (src[L.lp] && src[L.lp] != '\n')
                ++L.lp;
        else
            break;
    }
    L.tks = L.lp;
    L.tkl = 1;
    if (!c)
        L.tk = T_EOF, L.tkl = 0;
    else if (c == '\n')
        L.tk = T_NL, ++L.lp;
    else if (c == '"' || (c == '/' && L.prev != T_NAME && L.prev != T_NUM &&
                          L.prev != T_STR && L.prev != T_RPAREN &&
                          L.prev != T_RBRACK && L.prev != T_DOLLAR &&
                          L.prev != T_INC && L.prev != T_DEC)) {
        char inclass = 0;
        L.tks = ++L.lp;
        while (src[L.lp] && (inclass || src[L.lp] != c)) {
            if (src[L.lp] == '\n')
                die("newline in string or regex");
            if (src[L.lp] == '\\' && src[L.lp + 1])
                ++L.lp;
            else if (c == '/' && src[L.lp] == '[')
                inclass = 1;
            else if (src[L.lp] == ']')
                inclass = 0;
            ++L.lp;
        }
        L.tkl = L.lp - L.tks;
        if (src[L.lp])
            ++L.lp;
        L.tk = c == '"' ? T_STR : T_ERE;
    } else if (isdigit((u8)c)) {
        while (isdigit((u8)src[L.lp]))
            ++L.lp;
        L.tkl = L.lp - L.tks;
        if (src[L.lp] == '.')               /* integer awk: drop fraction */
            for (++L.lp; isdigit((u8)src[L.lp]);)
                ++L.lp;
        L.tk = T_NUM;
    } else if (isalpha((u8)c) || c == '_') {
        while (isalnum((u8)src[L.lp]) || src[L.lp] == '_')
            ++L.lp;
        L.tkl = L.lp - L.tks;
        L.tk = T_NAME;
        for (i = 0; i < sizeof kwname / sizeof kwname[0]; ++i)
            if (strlen(kwname[i]) == L.tkl && !memcmp(kwname[i], src + L.tks, L.tkl))
                L.tk = (u8)(T_BEGIN + i);
    } else {
        for (q = ops2; *q; q += 2)
            if (q[0] == c && q[1] == src[L.lp + 1])
                break;
        if (*q) {
            L.tk = ops2t[(q - ops2) / 2];
            L.lp += 2;
            L.tkl = 2;
        } else if ((q = strchr(ops1, c)) != 0) {
            L.tk = ops1t[q - ops1];
            ++L.lp;
        } else
            die("unexpected character in program");
    }
    L.prev = L.tk;
}

static LC_FN void syntax(void)
{
    unsigned line = 1, i;
    char m[40];
    for (i = 0; i < L.tks; ++i)
        if (src[i] == '\n')
            ++line;
    strcpy(m, "syntax error at source line ");
    strcat(m, ltoa_((long)line));
    die(m);
}

static LC_FN void expect(u8 t)
{
    if (L.tk != t)
        syntax();
    next();
}

static LC_FN void opt_nl(void)
{
    while (L.tk == T_NL)
        next();
}

static LC_FN void opt_terms(void)
{
    while (L.tk == T_NL || L.tk == T_SEMI)
        next();
}

static LC_FN char *unescape(const char *s, unsigned n)
{
    char *o = xmalloc(n + 1), *p = o;
    const char *e = s + n;
    while (s < e) {
        char c = *s++;
        if (c == '\\' && s < e) {
            c = *s++;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'v': c = '\v'; break;
            case 'a': c = '\a'; break;
            case '/': case '"': case '\\': break;
            default:
                if (c >= '0' && c <= '7') {
                    u8 v = (u8)(c - '0'), k;
                    for (k = 0; k < 2 && s < e && *s >= '0' && *s <= '7'; ++k)
                        v = (u8)(v * 8 + (*s++ - '0'));
                    c = (char)v;
                } else
                    *p++ = '\\';
            }
        }
        *p++ = c;
    }
    *p = 0;
    return o;
}

/* ------------------------------------------------------------ byte code */
enum {
    OP_HALT, OP_POP, OP_CONST, OP_PUSH0, OP_PUSH1, OP_GETV, OP_GETF, OP_GETE,
    OP_ASSIGN, OP_INCDEC,
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_POW, /* order: arithmetic */
    OP_NEG, OP_NOT, OP_TONUM, OP_CAT,
    OP_LT, OP_LE, OP_GT, OP_GE, OP_EQ, OP_NE,      /* order: comparisons */
    OP_MATCH, OP_MATCH0, OP_PUSHRE, OP_IN, OP_JOIN,
    OP_JMP, OP_JZ, OP_JNZ,
    OP_PRINT, OP_PRINTF, OP_BUILTIN, OP_SPLIT, OP_SUBST,
    OP_DEL, OP_DELALL, OP_ITERINIT, OP_ITERNEXT, OP_ITERDROP, OP_NEXT, OP_EXIT
};
enum { K_VAR, K_FIELD, K_ELEM };
enum {
    B_LENGTH, B_SUBSTR, B_INDEX, B_SPLIT, B_SUB, B_GSUB, B_MATCH, B_SPRINTF,
    B_TOLOWER, B_TOUPPER, B_INT, B_SYSTEM, B_CLOSE, B_N
};
static const char *const bname[B_N] = {
    "length", "substr", "index", "split", "sub", "gsub", "match", "sprintf",
    "tolower", "toupper", "int", "system", "close"
};

static u8 *code;
static unsigned clen, ccap;
static Val consts[MAXC];
static u8 nconst;

static LC_FN void emit(u8 b)
{
    if (clen >= ccap) {
        ccap = ccap ? ccap * 2 : 512;
        code = (u8 *)xgrow(code, clen, ccap);
    }
    code[clen++] = b;
}

static LC_FN void emit2(u8 a, u8 b) { emit(a); emit(b); }

static LC_FN unsigned emitj(u8 op)
{
    emit(op);
    emit(0);
    emit(0);
    return clen - 2;
}

static LC_FN void patch(unsigned at, unsigned to)
{
    code[at] = (u8)to;
    code[at + 1] = (u8)(to >> 8);
}

static LC_FN void emitjto(u8 op, unsigned to) { patch(emitj(op), to); }

static LC_FN u8 addconst(void)
{
    if (nconst >= MAXC)
        die("too many constants");
    return nconst++;
}

/* lvalue tracking: the last primary that was an lvalue, if nothing followed */
static u8 lvk, lvs;
static unsigned lvpos, lvend;

static LC_FN u8 take_lvalue(void)
{
    if (!lvk || clen != lvend)
        return 0;
    clen = lvpos;                       /* drop the GET, keep the key code */
    return lvk;
}

static u8 nogt;                         /* inside print: '>' is redirection */

static LC_FN void expr(void);
static LC_FN void ternary(void);
static LC_FN void unary(void);
static LC_FN void concat(void);
static LC_FN void stmt(void);

static LC_FN u8 findb(void)
{
    u8 i;
    for (i = 0; i < B_N; ++i)
        if (strlen(bname[i]) == L.tkl && !memcmp(bname[i], src + L.tks, L.tkl))
            return i;
    return B_N;
}

static LC_FN u8 name_sym(void)
{
    u8 s;
    if (L.tk != T_NAME)
        syntax();
    s = intern(src + L.tks, L.tkl);
    next();
    return s;
}

/* a subscript list: expr {, expr} joined with SUBSEP */
static LC_FN void subscripts(u8 close)
{
    u8 save = nogt;
    nogt = 0;
    expr();
    while (L.tk == T_COMMA) {
        next();
        opt_nl();
        expr();
        emit(OP_JOIN);
    }
    nogt = save;
    expect(close);
}

static LC_FN void regex_or_expr(void)
{
    if (L.tk == T_ERE) {
        char *s = xstrndup(src + L.tks, L.tkl), *p, *q;
        for (p = q = s; *p; ++p)        /* "\/" in a regex literal is "/" */
            if (!(p[0] == '\\' && p[1] == '/'))
                *q++ = *p;
        *q = 0;
        if (nrx >= MAXRX)
            die("too many regular expressions");
        rxl[nrx] = s;
        emit2(OP_PUSHRE, nrx++);
        next();
    } else
        expr();
}

static LC_FN u8 lvalue_target(void);

static LC_FN void builtin(u8 b)
{
    u8 n = 0, save = nogt;
    next();
    if (b == B_LENGTH && L.tk != T_LPAREN) {
        emit(OP_PUSH0);
        emit(OP_GETF);
        emit2(OP_BUILTIN, B_LENGTH);
        emit(1);
        lvk = 0;
        return;
    }
    expect(T_LPAREN);
    nogt = 0;
    if (b == B_SPLIT) {
        u8 a;
        expr();
        expect(T_COMMA);
        a = name_sym();
        n = 1;
        if (L.tk == T_COMMA) {
            next();
            regex_or_expr();
            n = 2;
        }
        expect(T_RPAREN);
        emit2(OP_SPLIT, a);
        emit(n);
    } else if (b == B_SUB || b == B_GSUB) {
        u8 k = K_FIELD, s = 0;
        regex_or_expr();
        expect(T_COMMA);
        expr();
        if (L.tk == T_COMMA) {
            next();
            k = lvalue_target();
            s = lvs;
        } else
            emit(OP_PUSH0);
        expect(T_RPAREN);
        emit2(OP_SUBST, k);
        emit2(s, b == B_GSUB);
    } else {
        if (L.tk != T_RPAREN)
            for (;;) {
                if (b == B_MATCH && n == 1)
                    regex_or_expr();
                else
                    expr();
                ++n;
                if (L.tk != T_COMMA)
                    break;
                next();
                opt_nl();
            }
        expect(T_RPAREN);
        if (b == B_LENGTH && !n) {
            emit(OP_PUSH0);
            emit(OP_GETF);
            n = 1;
        }
        emit2(OP_BUILTIN, b);
        emit(n);
    }
    nogt = save;
    lvk = 0;
}

static LC_FN void primary(void)
{
    u8 s, b;
    switch (L.tk) {
    case T_NUM:
        s = addconst();
        consts[s].t = VNUM;
        consts[s].n = str2num(src + L.tks);
        next();
        if (consts[s].n == 0 || consts[s].n == 1) {
            emit(consts[s].n ? OP_PUSH1 : OP_PUSH0);
            --nconst;
        } else
            emit2(OP_CONST, s);
        lvk = 0;
        return;
    case T_STR:
        s = addconst();
        consts[s].t = VSTR;
        consts[s].s = unescape(src + L.tks, L.tkl);
        next();
        emit2(OP_CONST, s);
        lvk = 0;
        return;
    case T_ERE:
        regex_or_expr();
        code[clen - 2] = OP_MATCH0;     /* bare /re/ matches $0 */
        lvk = 0;
        return;
    case T_LPAREN:
        next();
        subscripts(T_RPAREN);           /* (a, b) builds a key for "in" */
        lvk = 0;
        return;
    case T_DOLLAR:
        next();
        if (L.tk == T_INC || L.tk == T_DEC)
            unary();
        else
            primary();
        lvpos = clen;
        emit(OP_GETF);
        lvend = clen;
        lvk = 1 + K_FIELD;
        return;
    case T_NAME:
        if ((b = findb()) < B_N) {
            builtin(b);
            return;
        }
        s = name_sym();
        if (L.tk == T_LBRACK) {
            next();
            subscripts(T_RBRACK);
            lvpos = clen;
            emit2(OP_GETE, s);
            lvk = 1 + K_ELEM;
        } else {
            lvpos = clen;
            emit2(OP_GETV, s);
            lvk = 1 + K_VAR;
        }
        lvs = s;
        lvend = clen;
        return;
    default:
        syntax();
    }
}

/* parse an lvalue for sub/gsub targets; leaves key code, returns kind */
static LC_FN u8 lvalue_target(void)
{
    u8 k;
    primary();
    if (!(k = take_lvalue()))
        syntax();
    return (u8)(k - 1);
}

static LC_FN void postfix(void)
{
    u8 k;
    primary();
    if ((L.tk == T_INC || L.tk == T_DEC) && (k = take_lvalue()) != 0) {
        emit2(OP_INCDEC, (u8)(k - 1));
        emit2(lvs, (u8)((L.tk == T_DEC) | 2));
        next();
        lvk = 0;
    }
}

static LC_FN void power(void)
{
    postfix();
    if (L.tk == T_POW) {
        next();
        unary();                        /* right associative, allows 2^-1 */
        emit(OP_POW);
        lvk = 0;
    }
}

static LC_FN void unary(void)
{
    u8 t = L.tk, k;
    if (t == T_INC || t == T_DEC) {
        next();
        postfix();
        if (!(k = take_lvalue()))
            syntax();
        emit2(OP_INCDEC, (u8)(k - 1));
        emit2(lvs, t == T_DEC);
        lvk = 0;
    } else if (t == T_MINUS || t == T_PLUS || t == T_NOT) {
        next();
        unary();
        emit(t == T_MINUS ? OP_NEG : t == T_NOT ? OP_NOT : OP_TONUM);
        lvk = 0;
    } else
        power();
}

static LC_FN void mult(void)
{
    unary();
    while (L.tk == T_STAR || L.tk == T_SLASH || L.tk == T_MOD) {
        u8 op = L.tk == T_STAR ? OP_MUL : L.tk == T_SLASH ? OP_DIV : OP_MOD;
        next();
        unary();
        emit(op);
        lvk = 0;
    }
}

static LC_FN void additive(void)
{
    mult();
    while (L.tk == T_PLUS || L.tk == T_MINUS) {
        u8 op = L.tk == T_PLUS ? OP_ADD : OP_SUB;
        next();
        mult();
        emit(op);
        lvk = 0;
    }
}

static LC_FN void concat(void)
{
    additive();
    while (L.tk == T_NAME || L.tk == T_NUM || L.tk == T_STR || L.tk == T_DOLLAR ||
           L.tk == T_LPAREN || L.tk == T_INC || L.tk == T_DEC) {
        additive();
        emit(OP_CAT);
        lvk = 0;
    }
}

static LC_FN void relational(void)
{
    u8 op;
    concat();
    switch (L.tk) {
    case T_LT: op = OP_LT; break;
    case T_LE: op = OP_LE; break;
    case T_GE: op = OP_GE; break;
    case T_EQ: op = OP_EQ; break;
    case T_NE: op = OP_NE; break;
    case T_GT:
        if (nogt)
            return;
        op = OP_GT;
        break;
    default:
        return;
    }
    next();
    concat();
    emit(op);
    lvk = 0;
}

static LC_FN void match(void)
{
    relational();
    while (L.tk == T_MATCH || L.tk == T_NMATCH) {
        u8 neg = L.tk == T_NMATCH;
        next();
        if (L.tk == T_ERE)
            regex_or_expr();
        else
            relational();
        emit(OP_MATCH);
        if (neg)
            emit(OP_NOT);
        lvk = 0;
    }
}

static LC_FN void inop(void)
{
    match();
    while (L.tk == T_IN) {
        next();
        emit2(OP_IN, name_sym());
        lvk = 0;
    }
}

static LC_FN void andop(void)
{
    inop();
    while (L.tk == T_AND) {
        unsigned f1, f2, e;
        next();
        opt_nl();
        f1 = emitj(OP_JZ);
        inop();
        f2 = emitj(OP_JZ);
        emit(OP_PUSH1);
        e = emitj(OP_JMP);
        patch(f1, clen);
        patch(f2, clen);
        emit(OP_PUSH0);
        patch(e, clen);
        lvk = 0;
    }
}

static LC_FN void orop(void)
{
    andop();
    while (L.tk == T_OR) {
        unsigned t1, t2, e;
        next();
        opt_nl();
        t1 = emitj(OP_JNZ);
        andop();
        t2 = emitj(OP_JNZ);
        emit(OP_PUSH0);
        e = emitj(OP_JMP);
        patch(t1, clen);
        patch(t2, clen);
        emit(OP_PUSH1);
        patch(e, clen);
        lvk = 0;
    }
}

static LC_FN void ternary(void)
{
    unsigned el, en;
    orop();
    if (L.tk != T_QMARK)
        return;
    next();
    opt_nl();
    el = emitj(OP_JZ);
    ternary();
    en = emitj(OP_JMP);
    opt_nl();
    expect(T_COLON);
    opt_nl();
    patch(el, clen);
    ternary();
    patch(en, clen);
    lvk = 0;
}

static LC_FN void expr(void)
{
    u8 t, k, op;
    ternary();
    t = L.tk;
    if (t != T_ASSIGN && (t < T_ADDEQ || t > T_POWEQ))
        return;
    if (!(k = take_lvalue()))
        syntax();
    op = lvs;
    next();
    opt_nl();
    expr();
    emit2(OP_ASSIGN, (u8)(k - 1));
    emit2(op, t == T_ASSIGN ? 0 : (u8)(OP_ADD + (t - T_ADDEQ)));
    lvk = 0;
}

/* ----------------------------------------------------------- statements */
#define MAXLOOP 8
#define MAXJ    12
static struct { unsigned brk[MAXJ], cont[MAXJ]; u8 nb, nc, iter; } loops[MAXLOOP];
static u8 nloop, iterdepth;

static LC_FN void loop_begin(u8 iter)
{
    if (nloop >= MAXLOOP)
        die("loops nested too deeply");
    loops[nloop].nb = loops[nloop].nc = 0;
    loops[nloop].iter = iter;
    ++nloop;
}

static LC_FN void loop_end(unsigned cont_to, unsigned brk_to)
{
    u8 i;
    --nloop;
    for (i = 0; i < loops[nloop].nc; ++i)
        patch(loops[nloop].cont[i], cont_to);
    for (i = 0; i < loops[nloop].nb; ++i)
        patch(loops[nloop].brk[i], brk_to);
}

static LC_FN void end_simple(void)
{
    if (L.tk == T_SEMI || L.tk == T_NL)
        next();
    else if (L.tk != T_RBRACE && L.tk != T_EOF)
        syntax();
}

static LC_FN void block(void)
{
    expect(T_LBRACE);
    opt_terms();
    while (L.tk != T_RBRACE) {
        if (L.tk == T_EOF)
            syntax();
        stmt();
        opt_terms();
    }
    next();
}

/* skip a balanced (...) whose '(' was already consumed */
static LC_FN void skip_parens(void)
{
    u8 d = 1;
    while (d) {
        if (L.tk == T_EOF)
            syntax();
        if (L.tk == T_LPAREN)
            ++d;
        else if (L.tk == T_RPAREN)
            --d;
        next();
    }
}

static LC_FN void simple_print(u8 op)
{
    u8 n = 0, f = 0;
    next();
    nogt = 1;
    if (L.tk == T_LPAREN) {
        /* print (a, b) > f: a parenthesized list only if a terminator follows */
        u8 t;
        Lex save = L;
        next();
        skip_parens();
        t = L.tk;
        L = save;
        if (t == T_NL || t == T_SEMI || t == T_RBRACE || t == T_EOF ||
            t == T_GT || t == T_APPEND || t == T_PIPE) {
            next();
            nogt = 0;
            if (L.tk != T_RPAREN)
                for (;;) {
                    expr();
                    ++n;
                    if (L.tk != T_COMMA)
                        break;
                    next();
                    opt_nl();
                }
            expect(T_RPAREN);
            nogt = 1;
            goto redir;
        }
    }
    if (L.tk != T_NL && L.tk != T_SEMI && L.tk != T_RBRACE && L.tk != T_EOF &&
        L.tk != T_GT && L.tk != T_APPEND && L.tk != T_PIPE)
        for (;;) {
            expr();
            ++n;
            if (L.tk != T_COMMA)
                break;
            next();
            opt_nl();
        }
redir:
    if (L.tk == T_GT || L.tk == T_APPEND || L.tk == T_PIPE) {
        f = L.tk == T_GT ? 1 : L.tk == T_APPEND ? 2 : 3;
        next();
        concat();
    }
    nogt = 0;
    if (op == OP_PRINTF && !n)
        syntax();
    emit2(op, n);
    emit(f);
    end_simple();
}

static LC_FN void stmt(void)
{
    unsigned a, b, c;
    u8 s, t;
    Lex save;

    switch (L.tk) {
    case T_LBRACE:
        block();
        return;
    case T_SEMI:
        next();
        return;
    case T_IF:
        next();
        expect(T_LPAREN);
        expr();
        expect(T_RPAREN);
        opt_nl();
        a = emitj(OP_JZ);
        stmt();
        save = L;
        opt_terms();
        if (L.tk == T_ELSE) {
            next();
            opt_nl();
            b = emitj(OP_JMP);
            patch(a, clen);
            stmt();
            patch(b, clen);
        } else {
            L = save;
            patch(a, clen);
        }
        return;
    case T_WHILE:
        next();
        expect(T_LPAREN);
        a = clen;
        expr();
        expect(T_RPAREN);
        if (L.tk == T_SEMI) {           /* "while (c);" */
            next();
            emitjto(OP_JNZ, a);
            return;
        }
        opt_nl();
        b = emitj(OP_JZ);
        loop_begin(0);
        stmt();
        emitjto(OP_JMP, a);
        patch(b, clen);
        loop_end(a, clen);
        return;
    case T_DO:
        next();
        opt_nl();
        a = clen;
        loop_begin(0);
        stmt();
        opt_terms();
        expect(T_WHILE);
        expect(T_LPAREN);
        c = clen;
        expr();
        expect(T_RPAREN);
        emitjto(OP_JNZ, a);
        loop_end(c, clen);
        end_simple();
        return;
    case T_FOR:
        next();
        expect(T_LPAREN);
        save = L;
        if (L.tk == T_NAME) {
            next();
            if (L.tk == T_IN) {
                next();
                if (L.tk == T_NAME) {
                    next();
                    t = L.tk;
                    L = save;
                    if (t == T_RPAREN) {
                        s = name_sym();
                        next();         /* in */
                        t = name_sym();
                        expect(T_RPAREN);
                        opt_nl();
                        emit2(OP_ITERINIT, t);
                        a = clen;
                        emit2(OP_ITERNEXT, s);
                        b = clen;
                        emit(0);
                        emit(0);
                        loop_begin(1);
                        stmt();
                        emitjto(OP_JMP, a);
                        c = clen;
                        emit(OP_ITERDROP);
                        patch(b, clen);
                        loop_end(a, c);
                        return;
                    }
                }
            }
        }
        L = save;
        if (L.tk != T_SEMI) {
            expr();
            emit(OP_POP);
        }
        expect(T_SEMI);
        opt_nl();
        a = clen;                       /* condition */
        b = NONE;
        if (L.tk != T_SEMI) {
            expr();
            b = emitj(OP_JZ);
        }
        expect(T_SEMI);
        opt_nl();
        save = L;                       /* step: compiled after the body */
        if (L.tk != T_RPAREN)
            skip_parens();
        else
            next();
        opt_nl();
        loop_begin(0);
        stmt();
        {
            Lex after = L;
            c = clen;
            L = save;
            if (L.tk != T_RPAREN) {
                expr();
                emit(OP_POP);
            }
            L = after;
        }
        emitjto(OP_JMP, a);
        if (b != NONE)
            patch(b, clen);
        loop_end(c, clen);
        return;
    case T_BREAK:
    case T_CONTINUE:
        if (!nloop)
            syntax();
        t = L.tk;
        next();
        if (t == T_BREAK) {
            if (loops[nloop - 1].nb >= MAXJ)
                die("too many breaks");
            loops[nloop - 1].brk[loops[nloop - 1].nb++] = emitj(OP_JMP);
        } else {
            if (loops[nloop - 1].nc >= MAXJ)
                die("too many continues");
            loops[nloop - 1].cont[loops[nloop - 1].nc++] = emitj(OP_JMP);
        }
        end_simple();
        return;
    case T_NEXT:
        next();
        emit(OP_NEXT);
        end_simple();
        return;
    case T_EXIT:
        next();
        if (L.tk != T_NL && L.tk != T_SEMI && L.tk != T_RBRACE && L.tk != T_EOF) {
            expr();
            emit2(OP_EXIT, 1);
        } else
            emit2(OP_EXIT, 0);
        end_simple();
        return;
    case T_DELETE:
        next();
        s = name_sym();
        if (L.tk == T_LBRACK) {
            next();
            subscripts(T_RBRACK);
            emit2(OP_DEL, s);
        } else
            emit2(OP_DELALL, s);
        end_simple();
        return;
    case T_PRINT:
        simple_print(OP_PRINT);
        return;
    case T_PRINTF:
        simple_print(OP_PRINTF);
        return;
    case T_GETLINE:
        die("getline is not supported");
        return;
    case T_FUNCTION:
        die("user-defined functions are not supported");
        return;
    default:
        expr();
        emit(OP_POP);
        end_simple();
    }
}

/* ---------------------------------------------------------------- rules */
static struct { u8 kind, inrange; unsigned p1, p2, act; } rules[MAXR];
static u8 nrules, has_main;

static LC_FN void program(void)
{
    next();
    opt_terms();
    while (L.tk != T_EOF) {
        u8 r = nrules++;
        if (r >= MAXR)
            die("too many rules");
        rules[r].p1 = rules[r].p2 = rules[r].act = NONE;
        if (L.tk == T_BEGIN || L.tk == T_END) {
            rules[r].kind = L.tk == T_BEGIN ? 1 : 2;
            next();
            opt_nl();
            if (L.tk != T_LBRACE)
                syntax();
        } else {
            has_main = 1;
            if (L.tk != T_LBRACE) {
                rules[r].p1 = clen;
                expr();
                emit(OP_HALT);
                if (L.tk == T_COMMA) {
                    next();
                    opt_nl();
                    rules[r].p2 = clen;
                    expr();
                    emit(OP_HALT);
                }
            }
        }
        if (L.tk == T_LBRACE) {
            rules[r].act = clen;
            block();
            emit(OP_HALT);
        }
        if (rules[r].kind == 2)
            has_main = 1;               /* END needs the input read */
        opt_terms();
    }
}

/* ------------------------------------------------------------------- VM */
static Val stk[STK];
static u8 sp, flow, exitcode;
static struct { char **k; unsigned n, i; } its[MAXLOOP];

static Val *push(void)
{
    Val *v;
    if (sp >= STK)
        die("expression too complex");
    v = &stk[sp++];
    v->s = 0;
    v->n = 0;
    v->t = VNUM;
    return v;
}

static void pop1(void) { vfree(&stk[--sp]); }

static void iterdrop(void)
{
    unsigned i;
    --iterdepth;
    for (i = 0; i < its[iterdepth].n; ++i)
        free(its[iterdepth].k[i]);
    free(its[iterdepth].k);
}

static struct { char *name; int fd; int pid; } outs[MAXOUT];

static int run_sh(const char *cmd, const unsigned char *act)
{
    char *av[4];
    int pid;
    av[0] = (char *)"/bin/msh"; av[1] = (char *)"-c"; av[2] = (char *)cmd; av[3] = 0;
    pid = maux_spawn(av[0], av, act, maux_environ);
    if (pid < 0) {
        av[0] = (char *)"/bin/sh";
        pid = maux_spawn(av[0], av, act, maux_environ);
    }
    return pid;
}

static int wait_sh(int pid)
{
    int st, r;
    do {
        r = waitpid(pid, &st, 0);
    } while (r < 0 && errno == EINTR);
    return r < 0 ? -1 : st;
}

static int spawn_pipe_w(const char *cmd, int *pid_out)
{
    int fds[2], pid;
    unsigned char act[5];
    if (maux_pipe(fds) < 0)
        return -1;
    /* Only the redirected stdin is inherited from the pipe. */
    act[0] = MAUX_FDACT_DUP; act[1] = 0; act[2] = (unsigned char)fds[0];
    act[3] = MAUX_FDACT_END; act[4] = 0;
    pid = run_sh(cmd, act);
    if (pid < 0) {
        int saved = errno;
        close(fds[0]); close(fds[1]);
        errno = saved;
        return -1;
    }
    close(fds[0]);
    *pid_out = pid;
    return fds[1];
}

static int getout(const char *name, u8 how)
{
    u8 i, f = MAXOUT;
    int fd, pid = 0;
    for (i = 0; i < MAXOUT; ++i) {
        if (outs[i].name && !strcmp(outs[i].name, name))
            return outs[i].fd;
        if (!outs[i].name && f == MAXOUT)
            f = i;
    }
    if (f == MAXOUT)
        die("too many output files");
    out_flush();
    if (how == 3)
        fd = spawn_pipe_w(name, &pid);
    else
        fd = open(name, O_WRONLY | O_CREAT | (how == 2 ? O_APPEND : O_TRUNC), 0644);
    if (fd < 0) {
        fd_puts(2, "awk: can't redirect to ");
        fd_puts(2, name);
        fd_write_all(2, "\n", 1);
        exit(2);
    }
    outs[f].fd = fd;
    outs[f].pid = pid;
    outs[f].name = xstrdup(name);
    return fd;
}

static int closeout(const char *name)
{
    u8 i;
    int r = -1;
    for (i = 0; i < MAXOUT; ++i)
        if (outs[i].name && (!name || !strcmp(outs[i].name, name))) {
            r = close(outs[i].fd);
            if (outs[i].pid > 0)
                r = wait_sh(outs[i].pid);
            free(outs[i].name);
            outs[i].name = 0;
        }
    return r;
}

/* lvalue access: K_VAR uses gv[s], K_FIELD key = field number, K_ELEM a[key] */
static void lvget(u8 k, u8 s, const Val *key, Val *out)
{
    if (k == K_FIELD) {
        out->s = 0;
        out->t = VSTR;
        setinput(out, getfield(tonum(key)));
    } else if (k == K_ELEM)
        vcopy(out, &lookup(s, tostr(key), 1)->v);
    else {
        if (s == V_NF)
            ensure_split();
        vcopy(out, &gv[s]);
    }
}

static void lvset(u8 k, u8 s, const Val *key, const Val *v)
{
    Val *d;
    if (k == K_FIELD) {
        char *t = xstrdup(tostr(v));
        setfield(tonum(key), t);
        free(t);
        return;
    }
    if (k == K_ELEM)
        d = &lookup(s, tostr(key), 1)->v;
    else {
        if (s == V_NF) {
            setnf(tonum(v));
            return;
        }
        d = &gv[s];
    }
    vfree(d);
    vcopy(d, v);
}

static void arith(u8 op, Val *a, Val *b)
{
    long x = tonum(a), y = tonum(b), r = 1;
    vfree(a);
    vfree(b);
    switch (op) {
    case OP_ADD: r = x + y; break;
    case OP_SUB: r = x - y; break;
    case OP_MUL: r = x * y; break;
    case OP_DIV:
    case OP_MOD:
        if (!y)
            die("division by zero");
        r = op == OP_DIV ? x / y : x % y;
        break;
    default:
        if (y < 0)
            r = (x == 1) ? 1 : 0;
        else
            while (y-- > 0)
                r *= x;
    }
    a->t = VNUM;
    a->n = r;
}

static int compare(const Val *a, const Val *b)
{
    if (a->t != VSTR && b->t != VSTR && a->t != VRE && b->t != VRE) {
        long x = tonum(a), y = tonum(b);
        return x < y ? -1 : x > y;
    }
    return strcmp(tostr(a), tostr(b));
}

/* dynamic string builder */
static char *sb;
static unsigned sblen, sbcap;

static void sbputn(const char *s, unsigned n)
{
    if (sblen + n + 1 > sbcap) {
        sbcap = (sblen + n + 1) * 2;
        sb = (char *)xgrow(sb, sblen, sbcap);
    }
    memcpy(sb + sblen, s, n);
    sblen += n;
    sb[sblen] = 0;
}

static void sbputs(const char *s) { sbputn(s, strlen(s)); }

static char *sbtake(void)
{
    char *r = sb ? sb : xstrdup("");
    sb = 0;
    sblen = sbcap = 0;
    return r;
}

static void pad(unsigned w, unsigned l, char c)
{
    while (w-- > l)
        sbputn(&c, 1);
}

/* printf/sprintf formatting; integers only (%f %e %g print as %d), zero stdio */
static char *format(const char *f, Val *av, u8 ac)
{
    static const char digl[] = "0123456789abcdef";
    static const char digu[] = "0123456789ABCDEF";
    u8 ai = 0;
    while (*f) {
        const char *p = f, *str;
        unsigned w = 0, prec = 0xFFFF, l;
        u8 left = 0, zpad = 0, plus = 0, spc = 0, alt = 0;
        char conv;
        if (*f != '%') {
            while (*f && *f != '%')
                ++f;
            sbputn(p, (unsigned)(f - p));
            continue;
        }
        ++f;
        if (*f == '%') {
            sbputn("%", 1);
            ++f;
            continue;
        }
        while (*f && strchr("-+ #0", *f)) {
            if (*f == '-') left = 1;
            else if (*f == '0') zpad = 1;
            else if (*f == '+') plus = 1;
            else if (*f == ' ') spc = 1;
            else if (*f == '#') alt = 1;
            ++f;
        }
        if (*f == '*') {
            long v = ai < ac ? tonum(&av[ai++]) : 0;
            if (v < 0)
                left = 1, v = -v;
            w = (unsigned)v;
            ++f;
        } else
            while (isdigit((u8)*f))
                w = w * 10 + (unsigned)(*f++ - '0');
        if (*f == '.') {
            prec = 0;
            ++f;
            while (isdigit((u8)*f))
                prec = prec * 10 + (unsigned)(*f++ - '0');
        }
        if (w > 40)
            w = 40;
        conv = *f ? *f++ : 's';
        if (conv == 's' || conv == 'c') {
            char ch[2];
            if (conv == 'c') {
                Val *v = ai < ac ? &av[ai] : 0;
                ch[0] = v && v->t != VNUM && v->s ? v->s[0] : v ? (char)tonum(v) : 0;
                ch[1] = 0;
                str = ch;
                prec = 1;
            } else
                str = ai < ac ? tostr(&av[ai]) : "";
            ++ai;
            l = strlen(str);
            if (l > prec)
                l = prec;
            if (!left)
                pad(w, l, ' ');
            sbputn(str, l);
            if (left)
                pad(w, l, ' ');
            continue;
        }
        {
            long v = ai < ac ? tonum(&av[ai]) : 0;
            unsigned long u;
            char dbuf[16], pfx[3];
            u8 dl = 0, pl = 0, base = 10;
            const char *dig = digl;
            unsigned zneed = 0, tot;
            ++ai;
            if (conv == 'o') base = 8;
            else if (conv == 'x') base = 16;
            else if (conv == 'X') base = 16, dig = digu;
            if (conv == 'u' || conv == 'o' || conv == 'x' || conv == 'X') {
                u = (unsigned long)v;
                if (alt && u) {
                    if (conv == 'o') pfx[pl++] = '0';
                    else if (conv == 'x' || conv == 'X') { pfx[pl++] = '0'; pfx[pl++] = conv; }
                }
            } else {
                if (v < 0) {
                    pfx[pl++] = '-';
                    u = 0UL - (unsigned long)v;
                } else {
                    u = (unsigned long)v;
                    if (plus) pfx[pl++] = '+';
                    else if (spc) pfx[pl++] = ' ';
                }
            }
            if (!(prec == 0 && u == 0)) {
                do {
                    dbuf[dl++] = dig[u % base];
                    u /= base;
                } while (u);
            }
            if (prec != 0xFFFF && prec > dl)
                zneed = prec - dl;
            else if (zpad && !left && prec == 0xFFFF && w > pl + dl)
                zneed = w - pl - dl;
            tot = pl + zneed + dl;
            if (!left && w > tot)
                pad(w, tot, ' ');
            if (pl)
                sbputn(pfx, pl);
            while (zneed--)
                sbputn("0", 1);
            while (dl)
                sbputn(&dbuf[--dl], 1);
            if (left && w > tot)
                pad(w, tot, ' ');
        }
    }
    return sbtake();
}

static LC_FN void builtin_run(u8 b, Val *a, u8 n, Val *r)
{
    const char *s = n ? tostr(&a[0]) : "";
    long m, k, l;
    regmatch_t rm;
    char *t, *q;
    switch (b) {
    case B_LENGTH:
        r->n = (long)strlen(s);
        break;
    case B_SUBSTR:
        l = (long)strlen(s);
        m = n > 1 ? tonum(&a[1]) : 1;
        k = n > 2 ? tonum(&a[2]) : l + 1;
        if (m < 1) {
            k += m - 1;
            m = 1;
        }
        if (m > l || k <= 0) {
            setstr(r, xstrdup(""));
            break;
        }
        if (m - 1 + k > l)
            k = l - m + 1;
        setstr(r, xstrndup(s + m - 1, (unsigned)k));
        break;
    case B_INDEX: {
        const char *f = strstr(s, n > 1 ? tostr(&a[1]) : "");
        r->n = f ? (long)(f - s) + 1 : 0;
        break;
    }
    case B_TOLOWER:
    case B_TOUPPER:
        t = xstrdup(s);
        for (q = t; *q; ++q)
            *q = (char)(b == B_TOLOWER ? tolower((u8)*q) : toupper((u8)*q));
        setstr(r, t);
        break;
    case B_INT:
        r->n = n ? tonum(&a[0]) : 0;
        break;
    case B_SPRINTF:
        if (n)
            setstr(r, format(s, a + 1, (u8)(n - 1)));
        break;
    case B_MATCH:
        if (n > 1 && !re_exec(valre(&a[1]), s, &rm, 0)) {
            r->n = rm.rm_so + 1;
            setnum(&gv[V_RSTART], r->n);
            setnum(&gv[V_RLENGTH], rm.rm_eo - rm.rm_so);
        } else {
            setnum(&gv[V_RSTART], 0);
            setnum(&gv[V_RLENGTH], -1);
        }
        break;
    case B_SYSTEM: {
        int pid, st = 0;
        out_flush();
        pid = run_sh(s, 0);
        if (pid < 0)
            r->n = -1;
        else {
            st = wait_sh(pid);
            r->n = st > 255 ? st >> 8 : st;
        }
        break;
    }
    case B_CLOSE:
        out_flush();
        r->n = closeout(s);
        break;
    }
}

/* sub/gsub: replace matches of re in target with repl ('&' = match) */
static LC_FN long subst(const Val *re, const char *repl, const char *s, u8 global, char **out)
{
    const char *rx = valre(re);
    regmatch_t m;
    long cnt = 0;
    const char *p = s, *q;
    u8 fl = 0;
    while (!re_exec(rx, p, &m, fl)) {
        sbputn(p, (unsigned)m.rm_so);
        for (q = repl; *q; ++q) {
            if (*q == '\\' && (q[1] == '&' || q[1] == '\\'))
                sbputn(++q, 1);
            else if (*q == '&')
                sbputn(p + m.rm_so, (unsigned)(m.rm_eo - m.rm_so));
            else
                sbputn(q, 1);
        }
        ++cnt;
        if (m.rm_eo == m.rm_so) {       /* empty match: copy one char */
            if (!p[m.rm_eo])
                break;
            sbputn(p + m.rm_eo, 1);
            p += m.rm_eo + 1;
        } else
            p += m.rm_eo;
        fl = REG_NOTBOL;
        if (!global || !*p)
            break;
    }
    if (cnt) {
        sbputs(p);
        *out = sbtake();
    } else {
        free(sb);
        sb = 0;
        sblen = sbcap = 0;
    }
    return cnt;
}

static void run(unsigned pc)
{
    for (;;) {
        u8 op = code[pc++], k, s, x;
        Val *a = &stk[sp - 1], *b = a - 1, v;
        switch (op) {
        case OP_HALT:
            return;
        case OP_POP:
            pop1();
            break;
        case OP_CONST:
            vcopy(push(), &consts[code[pc++]]);
            break;
        case OP_PUSH0:
        case OP_PUSH1:
            push()->n = op == OP_PUSH1;
            break;
        case OP_GETV:
            s = code[pc++];
            if (s == V_NF)
                ensure_split();
            vcopy(push(), &gv[s]);
            break;
        case OP_GETF:
            v.s = 0;
            setinput(&v, getfield(tonum(a)));
            vfree(a);
            *a = v;
            break;
        case OP_GETE:
            vcopy(&v, &lookup(code[pc++], tostr(a), 1)->v);
            vfree(a);
            *a = v;
            break;
        case OP_ASSIGN:                 /* [key] rhs -> rhs */
            k = code[pc++];
            s = code[pc++];
            x = code[pc++];
            if (x) {
                lvget(k, s, k != K_VAR ? b : 0, &v);
                arith(x, &v, a);
                *a = v;
            }
            lvset(k, s, k != K_VAR ? b : 0, a);
            if (k != K_VAR) {
                vfree(b);
                *b = *a;
                --sp;
            }
            break;
        case OP_INCDEC: {               /* [key] -> value */
            long old;
            k = code[pc++];
            s = code[pc++];
            x = code[pc++];
            if (k == K_VAR)
                a = push();
            lvget(k, s, a, &v);
            old = tonum(&v);
            vfree(&v);
            v.t = VNUM;
            v.n = old + ((x & 1) ? -1 : 1);
            lvset(k, s, a, &v);
            setnum(a, (x & 2) ? old : v.n);
            break;
        }
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW:
            arith(op, b, a);
            --sp;
            break;
        case OP_NEG:
            setnum(a, -tonum(a));
            break;
        case OP_NOT:
            setnum(a, !truthy(a));
            break;
        case OP_TONUM:
            setnum(a, tonum(a));
            break;
        case OP_CAT:
            sbputs(tostr(b));
            sbputs(tostr(a));
            pop1();
            setstr(b, sbtake());
            break;
        case OP_LT: case OP_LE: case OP_GT: case OP_GE: case OP_EQ: case OP_NE: {
            int c = compare(b, a);
            pop1();
            setnum(b, op == OP_LT ? c < 0 : op == OP_LE ? c <= 0 : op == OP_GT ? c > 0 :
                      op == OP_GE ? c >= 0 : op == OP_EQ ? c == 0 : c != 0);
            break;
        }
        case OP_MATCH:
            x = !re_exec(valre(a), tostr(b), 0, 0);
            pop1();
            setnum(b, x);
            break;
        case OP_MATCH0:
            push()->n = !re_exec(rxl[code[pc++]], rec, 0, 0);
            break;
        case OP_PUSHRE:
            a = push();
            a->t = VRE;
            a->n = code[pc++];
            break;
        case OP_IN:
            setnum(a, lookup(code[pc++], tostr(a), 0) != 0);
            break;
        case OP_JOIN:
            sbputs(tostr(b));
            sbputs(tostr(&gv[V_SUBSEP]));
            sbputs(tostr(a));
            pop1();
            setstr(b, sbtake());
            break;
        case OP_JMP:
            pc = code[pc] | (unsigned)code[pc + 1] << 8;
            break;
        case OP_JZ:
        case OP_JNZ:
            x = truthy(a);
            pop1();
            if (x == (op == OP_JNZ))
                pc = code[pc] | (unsigned)code[pc + 1] << 8;
            else
                pc += 2;
            break;
        case OP_PRINT:
        case OP_PRINTF: {
            int o = 1;
            u8 n = code[pc++], f = code[pc++], i;
            Val *args;
            if (f) {
                o = getout(tostr(a), f);
                pop1();
            }
            args = &stk[sp - n];
            if (op == OP_PRINTF) {
                char *t = format(tostr(args), args + 1, (u8)(n - 1));
                fd_puts(o, t);
                free(t);
            } else {
                if (!n)
                    fd_puts(o, rec);
                for (i = 0; i < n; ++i) {
                    if (i)
                        fd_puts(o, tostr(&gv[V_OFS]));
                    fd_puts(o, tostr(&args[i]));
                }
                fd_puts(o, tostr(&gv[V_ORS]));
            }
            while (n--)
                pop1();
            break;
        }
        case OP_BUILTIN: {
            u8 bi = code[pc++], n = code[pc++];
            v.s = 0;
            v.n = 0;
            v.t = VNUM;
            builtin_run(bi, &stk[sp - n], n, &v);
            while (n--)
                pop1();
            *push() = v;
            break;
        }
        case OP_SPLIT: {                /* s [fs] -> count */
            u8 ar = code[pc++], n = code[pc++], cnt, i;
            char *parts[MAXF], *t;
            const char *fs = " ";
            Val *sv = &stk[sp - n];
            t = xstrdup(tostr(sv));
            if (n > 1)
                fs = valre(a);
            else
                fs = tostr(&gv[V_FS]);
            delall(ar);
            cnt = dosplit(t, fs, parts, MAXF);
            for (i = 0; i < cnt; ++i)
                setinput(&lookup(ar, ltoa_(i + 1), 1)->v, parts[i]);
            free(t);
            while (n--)
                pop1();
            push()->n = cnt;
            break;
        }
        case OP_SUBST: {                /* re repl [key] -> count */
            Val *key, *repl, cur;
            char *res = 0;
            long cnt;
            k = code[pc++];
            s = code[pc++];
            x = code[pc++];
            key = k != K_VAR ? a : 0;
            repl = key ? b : a;
            lvget(k, s, key, &cur);
            cnt = subst(repl - 1, tostr(repl), tostr(&cur), x, &res);
            vfree(&cur);
            if (cnt) {
                cur.t = VSTR;
                cur.s = res;
                lvset(k, s, key, &cur);
                vfree(&cur);
            }
            pop1();
            pop1();
            if (key)
                pop1();
            push()->n = cnt;
            break;
        }
        case OP_DEL:
            delelem(code[pc++], tostr(a));
            pop1();
            break;
        case OP_DELALL:
            delall(code[pc++]);
            break;
        case OP_ITERINIT: {
            Arr *ar = garr[code[pc++]];
            Elem *e;
            unsigned n = 0;
            u8 i;
            if (iterdepth >= MAXLOOP)
                die("for-in nested too deeply");
            if (ar)
                for (i = 0; i < 16; ++i)
                    for (e = ar->b[i]; e; e = e->next)
                        ++n;
            its[iterdepth].k = (char **)xmalloc(n * sizeof(char *));
            its[iterdepth].n = n;
            its[iterdepth].i = 0;
            n = 0;
            if (ar)
                for (i = 0; i < 16; ++i)
                    for (e = ar->b[i]; e; e = e->next)
                        its[iterdepth].k[n++] = xstrdup(e->key);
            ++iterdepth;
            break;
        }
        case OP_ITERNEXT:
            s = code[pc++];
            if (its[iterdepth - 1].i < its[iterdepth - 1].n) {
                setinput(&gv[s], its[iterdepth - 1].k[its[iterdepth - 1].i++]);
                pc += 2;
            } else {
                iterdrop();
                pc = code[pc] | (unsigned)code[pc + 1] << 8;
            }
            break;
        case OP_ITERDROP:
            iterdrop();
            break;
        case OP_NEXT:
            flow = 1;
            return;
        case OP_EXIT:
            if (code[pc]) {
                exitcode = (u8)tonum(a);
                pop1();
            }
            flow = 2;
            return;
        default:
            die("bad op");
        }
    }
}

static void reset_vm(void)
{
    while (sp)
        pop1();
    while (iterdepth)
        iterdrop();
}

static void runrules(u8 kind)
{
    u8 i, ok;
    for (i = 0; i < nrules && flow != 2; ++i) {
        if (rules[i].kind != kind)
            continue;
        if (kind == 0 && rules[i].p1 != NONE) {
            run(rules[i].p1);
            ok = truthy(&stk[sp - 1]);
            reset_vm();
            if (rules[i].p2 != NONE) {
                if (!rules[i].inrange && ok)
                    rules[i].inrange = 1;
                ok = rules[i].inrange;
                if (ok) {
                    run(rules[i].p2);
                    if (truthy(&stk[sp - 1]))
                        rules[i].inrange = 0;
                    reset_vm();
                }
            }
            if (!ok)
                continue;
        }
        if (rules[i].act == NONE) {
            fd_puts(1, rec);
            fd_puts(1, tostr(&gv[V_ORS]));
        } else {
            run(rules[i].act);
            reset_vm();
        }
        if (flow == 1) {
            if (kind == 0)
                break;
            flow = 0;
        }
    }
}

/* ---------------------------------------------------------------- input */
static void process(int fd)
{
    static char in[256];
    unsigned len = 0;
    int n, i;
    for (;;) {
        n = read(fd, in, sizeof in);
        if (n < 0)
            die("read error");
        for (i = 0; i <= n; ++i) {
            char c;
            if (i == n) {
                if (n || !len)
                    break;
                c = '\n';
            } else {
                c = in[i] & 0x7F;
                if (c == '\r')
                    c = '\n';
            }
            if (c != '\n') {
                if (len < RECMAX - 1)
                    rec[len++] = c;
                continue;
            }
            rec[len] = 0;
            len = 0;
            split_ok = 0;
            setnum(&gv[V_NR], tonum(&gv[V_NR]) + 1);
            setnum(&gv[V_FNR], tonum(&gv[V_FNR]) + 1);
            runrules(0);
            if (flow == 2)
                return;
            flow = 0;
        }
        if (!n)
            return;
    }
}

static u8 assign_arg(const char *a)
{
    const char *e = strchr(a, '='), *p;
    char *v;
    if (!e || e == a || !(isalpha((u8)*a) || *a == '_'))
        return 0;
    for (p = a; p < e; ++p)
        if (!isalnum((u8)*p) && *p != '_')
            return 0;
    v = unescape(e + 1, strlen(e + 1));
    setinput(&gv[intern(a, (unsigned)(e - a))], v);
    free(v);
    return 1;
}

static LC_FN char *slurp(const char *path)
{
    char in[128];
    int fd = open(path, O_RDONLY), n, i;
    if (fd < 0)
        die("can't open program file");
    while ((n = read(fd, in, sizeof in)) > 0)
        for (i = 0; i < n; ++i) {
            char c = in[i] & 0x7F;
            sbputn(c == '\r' ? "\n" : &c, 1);
        }
    close(fd);
    return sbtake();
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fd_puts(2, "usage: awk [-F fs] [-v var=val] [-f progfile | 'prog'] [file ...]\n");
        return 0;
    }
    int i = 1, fd;
    u8 any = 0;
    const char *pf = 0;

    for (fd = 0; fd < V_NPRE; ++fd)
        intern(prenames[fd], strlen(prenames[fd]));
    setstr(&gv[V_FS], xstrdup(" "));
    setstr(&gv[V_OFS], xstrdup(" "));
    setstr(&gv[V_ORS], xstrdup("\n"));
    setstr(&gv[V_SUBSEP], xstrdup("\034"));
    setnum(&gv[V_NR], 0);
    setnum(&gv[V_FNR], 0);
    setnum(&gv[V_NF], 0);

    for (; i < argc && argv[i][0] == '-' && argv[i][1]; ++i) {
        char o = argv[i][1];
        const char *arg;
        if (o == '-') {
            ++i;
            break;
        }
        if (o != 'F' && o != 'v' && o != 'f')
            goto usage;
        arg = argv[i][2] ? argv[i] + 2 : (++i < argc ? argv[i] : 0);
        if (!arg)
            goto usage;
        if (o == 'F') {
            char *t = (arg[0] == 't' && !arg[1]) ? xstrdup("\t") : unescape(arg, strlen(arg));
            setstr(&gv[V_FS], t);
        } else if (o == 'v') {
            if (!assign_arg(arg))
                goto usage;
        } else
            pf = arg;
    }
    if (pf)
        src = slurp(pf);
    else if (i < argc)
        src = argv[i++];
    else
        goto usage;

    program();
    runrules(1);
    if (has_main && flow != 2) {
        for (; i < argc && flow != 2; ++i) {
            if (assign_arg(argv[i]))
                continue;
            any = 1;
            setnum(&gv[V_FNR], 0);
            setstr(&gv[V_FILENAME], xstrdup(argv[i]));
            if (!strcmp(argv[i], "-"))
                process(0);
            else {
                if ((fd = open(argv[i], O_RDONLY)) < 0) {
                    out_flush();
                    fd_puts(2, "awk: can't open file ");
                    fd_puts(2, argv[i]);
                    fd_write_all(2, "\n", 1);
                    exitcode = 2;
                    continue;
                }
                process(fd);
                close(fd);
            }
        }
        if (!any && flow != 2)
            process(0);
    }
    flow = 0;
    runrules(2);
    closeout(0);
    out_flush();
    _exit(exitcode);
    return exitcode;

usage:
    fd_puts(2, "usage: awk [-F fs] [-v var=val] [-f progfile | 'prog'] [file ...]\n");
    return 2;
}
