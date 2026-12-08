/* jq_core.h -- tiny JSON parser, printer and query filter (A2-649).
 *
 * Pure C99, no libc beyond <stdint.h> (the tools provide their own I/O):
 * the same file compiles for the 6502 target and the host unit test.
 * Every routine is `static inline`; a tool that uses part of it pays only
 * for what it references.
 *
 * Limits (documented, fail-fast): input <= JQ_IN_MAX bytes, <= 256 live
 * nodes, nesting <= JQ_MAX_DEPTH, query results <= JQ_MAX_NODES (an array
 * cannot fan out more than exist). Strings compact in place and numbers
 * are zero-copy slices, so no separate string store exists; small
 * generated integers use JQ_INT nodes (no text at all).
 * Numbers are opaque lexemes (no arithmetic anywhere): they round-trip
 * byte-for-byte, including exponents and redundant precision.
 *
 * Query language: `.` `|` `.key` `.[n]` `[n]` `.[]` chained paths,
 * `keys`, `length`. A bare `keys`/`length` stage is the builtin; after a
 * dot it is a plain field name (`{"keys":1} | .keys` works). Missing keys
 * and out-of-range indices yield null; mistyped `keys`/`length` fail.
 * `-r` prints strings raw; otherwise strings print quoted.
 */
#ifndef JQ_CORE_H
#define JQ_CORE_H

#include <stdint.h>

#define JQ_IN_MAX 4096u
#define JQ_MAX_NODES 256u
/* Measured on 65C02 (mos-sim --cmos): nesting parses+prints cleanly
 * through depth 40; 24 keeps wide margin under the 256 B HW stack. */
#define JQ_MAX_DEPTH 24u
#define JQ_MAX_RESULTS 256u
#define JQ_NONE 0xFFFFu

enum {
    JQ_NULL = 0,
    JQ_FALSE,
    JQ_TRUE,
    JQ_NUM,
    JQ_STR,
    JQ_ARR,
    JQ_OBJ,
    JQ_MEMBER, /* internal: object member (key + value + next) */
    JQ_INT     /* small non-negative integer (keys/length output) */
};

/* Nodes are indices, never pointers: the pool survives anywhere. */
typedef struct {
    uint8_t type;
    uint8_t _pad;
    uint16_t a;
    uint16_t b;
    uint16_t c;
} jq_node;
/* num/str: a = string offset, b = length.
 * arr: a = first child index (or JQ_NONE), b = count; children chain
 * through mnext[].
 * obj: a = first member index (or JQ_NONE), b = count.
 * member: a = key offset, b = key length; mval[] = value index,
 * mnext[] = next sibling member. (Links live in the parallel arrays so
 * every node stays 8 bytes.) */

typedef struct {
    jq_node node[JQ_MAX_NODES];
    uint16_t mval[JQ_MAX_NODES];  /* member -> value index */
    uint16_t mnext[JQ_MAX_NODES]; /* member/child -> next sibling index */
    uint16_t xbuf[JQ_MAX_RESULTS]; /* chain half 0 */
    uint16_t ybuf[JQ_MAX_RESULTS]; /* chain half 1 */
    uint16_t sbuf[JQ_MAX_RESULTS]; /* keys sort (never aliases xbuf) */
    uint8_t *text;               /* caller-owned input; string escapes are
                                  * compacted in place during parse */
    unsigned textlen;
    unsigned nnodes;
    char err[96];
} jq_ctx;

static inline void jq_init(jq_ctx *c)
{
    unsigned i;

    c->nnodes = 0;
    c->text = 0;
    c->textlen = 0;
    c->err[0] = '\0';
    for (i = 0; i < JQ_MAX_NODES; ++i) {
        c->node[i].type = JQ_NULL;
        c->mval[i] = JQ_NONE;
        c->mnext[i] = JQ_NONE;
    }
}

static inline void jq_fail(jq_ctx *c, const char *msg)
{
    unsigned i = 0;

    while (msg[i] && i + 1 < sizeof c->err) {
        c->err[i] = msg[i];
        ++i;
    }
    c->err[i] = '\0';
}

/* --- parser ------------------------------------------------------------ */

typedef struct {
    uint8_t *p;
    const uint8_t *end;
    unsigned depth;
} jq_in;

static inline void jq_skip_ws(jq_in *in)
{
    while (in->p < in->end) {
        uint8_t ch = *in->p;

        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r')
            ++in->p;
        else
            break;
    }
}

static inline int jq_new(jq_ctx *c, unsigned type)
{
    if (c->nnodes >= JQ_MAX_NODES)
        return -1;
    c->node[c->nnodes].type = (uint8_t)type;
    c->node[c->nnodes].a = 0;
    c->node[c->nnodes].b = 0;
    c->node[c->nnodes].c = 0;
    return (int)(c->nnodes++);
}

/* Parse \uXXXX; advances past the escape. Returns codepoint or -2 on error,
 * -3 when a high surrogate needs its low half (handled by the caller). */
static inline long jq_hex4(jq_in *in)
{
    long v = 0;
    int i;

    for (i = 0; i < 4; ++i) {
        uint8_t ch;

        if (in->p >= in->end)
            return -2;
        ch = *in->p++;
        v <<= 4;
        if (ch >= '0' && ch <= '9')
            v |= (long)(ch - '0');
        else if (ch >= 'a' && ch <= 'f')
            v |= (long)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F')
            v |= (long)(ch - 'A' + 10);
        else
            return -2;
    }
    return v;
}

/* Parse a "..." string starting at the quote; returns the node index or
 * -1. Escapes are decoded *in place* (the write cursor never passes the
 * read cursor: every escape consumes >= 1 input byte per output byte).
 * \uXXXX above ASCII becomes '?', with surrogate-pair combination when
 * both halves are present. */
static inline int jq_string(jq_ctx *c, jq_in *in)
{
    uint8_t *w;
    unsigned start;
    int ni;

    ++in->p; /* opening quote */
    ni = jq_new(c, JQ_STR);
    if (ni < 0) {
        jq_fail(c, "too many nodes");
        return -1;
    }
    start = (unsigned)(in->p - c->text);
    w = in->p;
    for (;;) {
        uint8_t ch;

        if (in->p >= in->end) {
            jq_fail(c, "unterminated string");
            return -1;
        }
        ch = *in->p++;
        if (ch == '"')
            break;
        if (ch == '\\') {
            long cp;

            if (in->p >= in->end) {
                jq_fail(c, "unterminated escape");
                return -1;
            }
            ch = *in->p++;
            if (ch == 'n')
                ch = '\n';
            else if (ch == 't')
                ch = '\t';
            else if (ch == 'r')
                ch = '\r';
            else if (ch == 'b')
                ch = '\b';
            else if (ch == 'f')
                ch = '\f';
            else if (ch != '"' && ch != '\\' && ch != '/' && ch != 'u') {
                jq_fail(c, "bad escape");
                return -1;
            }
            if (ch == 'u') {
                cp = jq_hex4(in);
                if (cp < 0) {
                    jq_fail(c, "bad \\u escape");
                    return -1;
                }
                if (cp >= 0xD800L && cp <= 0xDBFFL && in->p + 5 < in->end &&
                    in->p[0] == '\\' && in->p[1] == 'u') {
                    /* High surrogate: try the low half, else '?'. */
                    in->p += 2;
                    {
                        long lo = jq_hex4(in);

                        if (lo >= 0xDC00L && lo <= 0xDFFFL)
                            cp = 0x10000L + ((cp - 0xD800L) << 10) + (lo - 0xDC00L);
                        else
                            cp = '?';
                    }
                }
                ch = (cp >= 0 && cp < 128) ? (uint8_t)cp : (uint8_t)'?';
                *w++ = ch;
                continue;
            }
        } else if (ch < 0x20u) {
            jq_fail(c, "unescaped control character");
            return -1;
        }
        /* Safe: w trails the read cursor, which never passes the end. */
        *w++ = ch;
    }
    c->node[ni].a = (uint16_t)start;
    c->node[ni].b = (uint16_t)((unsigned)(w - c->text) - start);
    return ni;
}


/* Parse a literal, number, array or object value; returns the node or -1. */
static inline int jq_value(jq_ctx *c, jq_in *in);

static inline int jq_array(jq_ctx *c, jq_in *in)
{
    int ni, last = -1;
    unsigned count = 0;

    if (++in->depth > JQ_MAX_DEPTH) {
        jq_fail(c, "too deep");
        return -1;
    }
    ++in->p; /* [ */
    ni = jq_new(c, JQ_ARR);
    if (ni < 0) {
        jq_fail(c, "too many nodes");
        return -1;
    }
    c->node[ni].a = JQ_NONE;
    jq_skip_ws(in);
    if (in->p < in->end && *in->p == ']') {
        ++in->p;
        --in->depth;
        return ni;
    }
    for (;;) {
        int kid;

        jq_skip_ws(in);
        kid = jq_value(c, in);
        if (kid < 0) {
            --in->depth;
            return -1;
        }
        if (last < 0)
            c->node[ni].a = (uint16_t)kid;
        else
            c->mnext[last] = (uint16_t)kid;
        last = kid;
        ++count;
        jq_skip_ws(in);
        if (in->p >= in->end) {
            jq_fail(c, "unterminated array");
            --in->depth;
            return -1;
        }
        if (*in->p == ',') {
            ++in->p;
            continue;
        }
        if (*in->p == ']') {
            ++in->p;
            break;
        }
        jq_fail(c, "expected , or ]");
        --in->depth;
        return -1;
    }
    c->node[ni].b = (uint16_t)count;
    --in->depth;
    return ni;
}

static inline int jq_object(jq_ctx *c, jq_in *in)
{
    int ni, last = -1;
    unsigned count = 0;

    if (++in->depth > JQ_MAX_DEPTH) {
        jq_fail(c, "too deep");
        return -1;
    }
    ++in->p; /* { */
    ni = jq_new(c, JQ_OBJ);
    if (ni < 0) {
        jq_fail(c, "too many nodes");
        return -1;
    }
    c->node[ni].a = JQ_NONE;
    jq_skip_ws(in);
    if (in->p < in->end && *in->p == '}') {
        ++in->p;
        --in->depth;
        return ni;
    }
    for (;;) {
        int key, val, m;

        jq_skip_ws(in);
        if (in->p >= in->end || *in->p != '"') {
            jq_fail(c, "expected string key");
            --in->depth;
            return -1;
        }
        key = jq_string(c, in);
        if (key < 0) {
            --in->depth;
            return -1;
        }
        jq_skip_ws(in);
        if (in->p >= in->end || *in->p != ':') {
            jq_fail(c, "expected :");
            --in->depth;
            return -1;
        }
        ++in->p;
        jq_skip_ws(in);
        val = jq_value(c, in);
        if (val < 0) {
            --in->depth;
            return -1;
        }
        /* Reuse the key's node as the member (its string stays put). */
        m = key;
        c->node[m].type = JQ_MEMBER;
        c->mval[m] = (uint16_t)val;
        c->mnext[m] = JQ_NONE;
        if (last < 0)
            c->node[ni].a = (uint16_t)m;
        else
            c->mnext[last] = (uint16_t)m;
        last = m;
        ++count;
        jq_skip_ws(in);
        if (in->p >= in->end) {
            jq_fail(c, "unterminated object");
            --in->depth;
            return -1;
        }
        if (*in->p == ',') {
            ++in->p;
            continue;
        }
        if (*in->p == '}') {
            ++in->p;
            break;
        }
        jq_fail(c, "expected , or }");
        --in->depth;
        return -1;
    }
    c->node[ni].b = (uint16_t)count;
    --in->depth;
    return ni;
}

static inline int jq_number(jq_ctx *c, jq_in *in)
{
    uint8_t *q;
    int ni;
    unsigned len;

    q = in->p;
    if (q < in->end && (*q == '-'))
        ++q;
    {
        const uint8_t *intpart = q;

        while (q < in->end && *q >= '0' && *q <= '9')
            ++q;
        if (q == intpart) {
            jq_fail(c, "bad number");
            return -1;
        }
    }
    if (q < in->end && *q == '.') {
        const uint8_t *frac = ++q;

        while (q < in->end && *q >= '0' && *q <= '9')
            ++q;
        if (q == frac) {
            jq_fail(c, "bad number");
            return -1;
        }
    }
    if (q < in->end && (*q == 'e' || *q == 'E')) {
        uint8_t *r = q + 1;

        if (r < in->end && (*r == '+' || *r == '-'))
            ++r;
        if (r < in->end && *r >= '0' && *r <= '9') {
            q = r;
            while (q < in->end && *q >= '0' && *q <= '9')
                ++q;
        }
    }
    len = (unsigned)(q - in->p);
    if (!len) {
        jq_fail(c, "bad value");
        return -1;
    }
    ni = jq_new(c, JQ_NUM);
    if (ni < 0) {
        jq_fail(c, "too many nodes");
        return -1;
    }
    /* Zero-copy: the lexeme stays where it is; the printer emits it
     * verbatim, so numbers round-trip byte-for-byte. */
    if ((unsigned)(in->p - c->text) > 0xFFFFu ||
        (unsigned)(in->p - c->text) + len > 0xFFFFu ||
        (unsigned)(in->p - c->text) + len > c->textlen) {
        jq_fail(c, "number too long");
        return -1;
    }
    c->node[ni].a = (uint16_t)(in->p - c->text);
    c->node[ni].b = (uint16_t)len;
    in->p = q;
    return ni;
}

static inline int jq_value(jq_ctx *c, jq_in *in)
{
    uint8_t ch;

    jq_skip_ws(in);
    if (in->p >= in->end) {
        jq_fail(c, "unexpected end");
        return -1;
    }
    ch = *in->p;
    if (ch == '"')
        return jq_string(c, in);
    if (ch == '[')
        return jq_array(c, in);
    if (ch == '{')
        return jq_object(c, in);
    if (ch == '-' || (ch >= '0' && ch <= '9'))
        return jq_number(c, in);
    if (ch == 't') {
        static const char t[] = "true";

        if ((unsigned)(in->end - in->p) >= 4 && in->p[1] == t[1] &&
            in->p[2] == t[2] && in->p[3] == t[3]) {
            int ni = jq_new(c, JQ_TRUE);

            if (ni < 0) {
                jq_fail(c, "too many nodes");
                return -1;
            }
            in->p += 4;
            return ni;
        }
    } else if (ch == 'f') {
        static const char t[] = "false";

        if ((unsigned)(in->end - in->p) >= 5 && in->p[1] == t[1] &&
            in->p[2] == t[2] && in->p[3] == t[3] && in->p[4] == t[4]) {
            int ni = jq_new(c, JQ_FALSE);

            if (ni < 0) {
                jq_fail(c, "too many nodes");
                return -1;
            }
            in->p += 5;
            return ni;
        }
    } else if (ch == 'n') {
        static const char t[] = "null";

        if ((unsigned)(in->end - in->p) >= 4 && in->p[1] == t[1] &&
            in->p[2] == t[2] && in->p[3] == t[3]) {
            int ni = jq_new(c, JQ_NULL);

            if (ni < 0) {
                jq_fail(c, "too many nodes");
                return -1;
            }
            in->p += 4;
            return ni;
        }
    }
    jq_fail(c, "bad value");
    return -1;
}

/* Parse one whole document; trailing garbage fails. Returns the root.
 * The buffer is the string store: numbers slice it verbatim and string
 * escapes compact in place, so it must stay alive (and stay unmoved)
 * until printing is done. */
static inline int jq_parse(jq_ctx *c, uint8_t *buf, unsigned len)
{
    jq_in in;
    int root;

    c->text = buf;
    c->textlen = len;
    in.p = buf;
    in.end = buf + len;
    in.depth = 0;
    root = jq_value(c, &in);
    if (root < 0)
        return -1;
    jq_skip_ws(&in);
    if (in.p != in.end) {
        jq_fail(c, "trailing characters");
        return -1;
    }
    return root;
}

/* --- filter AST ---------------------------------------------------------
 * A filter is a chain of stages linked through `next[]` (JQ_NONE ends it).
 * Each stage is one of: identity, field (KEY with an inline name), INDEX,
 * EACH (.[], i.e. fan out), KEYS, LENGTH. Chained segments (`.a.b[0]`)
 * and pipes (`f | g`) are the same chain. Names live in a side buffer. */
enum {
    JQ_IDENT = 0,
    JQ_KEY,
    JQ_INDEX,
    JQ_EACH,
    JQ_KEYS,
    JQ_LENGTH
};

#define JQ_MAX_STAGES 32u
#define JQ_NAMEBUF 256u
typedef struct {
    uint8_t op;
    uint8_t _pad;
    uint16_t arg; /* KEY: name offset; INDEX: the index */
    uint16_t len; /* KEY: name length */
} jq_stage;

typedef struct {
    jq_stage st[JQ_MAX_STAGES];
    uint16_t next[JQ_MAX_STAGES];
    char names[JQ_NAMEBUF];
    unsigned nst;
    unsigned nnames;
} jq_prog;

static inline int jq_stage_new(jq_prog *p, unsigned op)
{
    if (p->nst >= JQ_MAX_STAGES)
        return -1;
    p->st[p->nst].op = (uint8_t)op;
    p->st[p->nst].arg = 0;
    p->st[p->nst].len = 0;
    p->next[p->nst] = JQ_NONE;
    return (int)(p->nst++);
}

static inline void jq_prog_init(jq_prog *p)
{
    p->nst = 0;
    p->nnames = 0;
}

/* Parse one bracket segment: "[n]" or "[]" with *pos at '['; advances
 * past ']' and returns the stage, or -1. */
static inline int jq_parse_bracket(jq_ctx *c, jq_prog *p, const char *s,
                                   unsigned len, unsigned *pos)
{
    unsigned i = *pos + 1; /* skip '[' */
    unsigned st;

    if (i < len && s[i] == ']') {
        ++i;
        st = (unsigned)jq_stage_new(p, JQ_EACH);
    } else {
        unsigned long n = 0;
        unsigned digits = 0;

        while (i < len && s[i] >= '0' && s[i] <= '9') {
            n = n * 10u + (unsigned)(s[i] - '0');
            ++i;
            ++digits;
        }
        if (!digits || n > 0xFFFFu || i >= len || s[i] != ']') {
            jq_fail(c, "bad index");
            return -1;
        }
        ++i;
        st = (unsigned)jq_stage_new(p, JQ_INDEX);
        if ((int)st >= 0)
            p->st[st].arg = (uint16_t)n;
    }
    if ((int)st < 0) {
        jq_fail(c, "filter too long");
        return -1;
    }
    *pos = i;
    return (int)st;
}

/* Parse one ".key" field with *pos at the first name char; advances past
 * the name and returns the KEY stage, or -1. */
static inline int jq_parse_field(jq_ctx *c, jq_prog *p, const char *s,
                                 unsigned len, unsigned *pos)
{
    unsigned start = *pos;
    unsigned i = start;
    unsigned k;
    int st;

    while (i < len &&
           ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') ||
            (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
        ++i;
    if (i == start) {
        jq_fail(c, "bad field name");
        return -1;
    }
    st = jq_stage_new(p, JQ_KEY);
    if (st < 0) {
        jq_fail(c, "filter too long");
        return -1;
    }
    if (p->nnames + (i - start) > JQ_NAMEBUF) {
        jq_fail(c, "filter too long");
        return -1;
    }
    p->st[st].arg = (uint16_t)p->nnames;
    p->st[st].len = (uint16_t)(i - start);
    for (k = start; k < i; ++k)
        p->names[p->nnames++] = s[k];
    *pos = i;
    return st;
}

/* Parse one stage (no pipes, no surrounding whitespace). Returns the first
 * stage index or -1. Grammar per stage: a run of segments, each ".key",
 * ".[n]", "[n]", ".[]" or "[]", or a bare "."; a stage with no leading
 * dot must be exactly "keys" or "length". */
static inline int jq_parse_stage(jq_ctx *c, jq_prog *p, const char *s,
                                 unsigned len)
{
    unsigned i = 0;
    int first = -1, prev = -1;

    if (!len) {
        jq_fail(c, "empty filter");
        return -1;
    }
    if (s[0] != '.') {
        int st;

        /* Bare builtin: keys | length (a bare field name is an error --
         * write .name for fields). */
        if ((len == 4 && s[0] == 'k' && s[1] == 'e' && s[2] == 'y' &&
             s[3] == 's'))
            st = jq_stage_new(p, JQ_KEYS);
        else if (len == 6 && s[0] == 'l' && s[1] == 'e' && s[2] == 'n' &&
                 s[3] == 'g' && s[4] == 't' && s[5] == 'h')
            st = jq_stage_new(p, JQ_LENGTH);
        else {
            jq_fail(c, "bad filter (fields need a leading dot)");
            return -1;
        }
        if (st < 0) {
            jq_fail(c, "filter too long");
            return -1;
        }
        return st;
    }
    while (i < len) {
        int st;

        if (s[i] == '.') {
            ++i;
            if (i < len && s[i] == '[') {
                st = jq_parse_bracket(c, p, s, len, &i);
            } else if (i >= len) {
                st = jq_stage_new(p, JQ_IDENT); /* trailing "." */
            } else if (s[i] == '.') {
                jq_fail(c, "bad filter (want .key, .[n], [n] or .[])");
                return -1;
            } else {
                st = jq_parse_field(c, p, s, len, &i);
            }
        } else if (s[i] == '[') {
            /* Bare [n] / [] (same as .[n] / .[]), as in stock jq. */
            st = jq_parse_bracket(c, p, s, len, &i);
        } else {
            jq_fail(c, "bad filter (want .key, .[n], [n] or .[])");
            return -1;
        }
        if (st < 0)
            return -1;
        if (prev >= 0)
            p->next[prev] = (uint16_t)st;
        else
            first = st;
        prev = st;
    }
    return first;
}

/* Split a full filter on top-level '|' (respecting "..." quotes) and parse
 * each piece, chaining the pieces. Returns the first stage or -1. */
static inline int jq_parse_filter(jq_ctx *c, jq_prog *p, const char *f)
{
    unsigned n = 0;
    int first = -1, prev = -1;

    jq_prog_init(p);
    for (;;) {
        unsigned start = n;
        int in_str = 0;
        int st;

        while (f[n] && (in_str || f[n] != '|')) {
            if (f[n] == '"')
                in_str = !in_str;
            ++n;
        }
        /* Trim ASCII whitespace around the piece. */
        while (f[start] == ' ' || f[start] == '\t')
            ++start;
        {
            unsigned end = n;

            while (end > start &&
                   (f[end - 1] == ' ' || f[end - 1] == '\t'))
                --end;
            st = jq_parse_stage(c, p, f + start, end - start);
        }
        if (st < 0)
            return -1;
        if (prev >= 0)
            p->next[prev] = (uint16_t)st;
        else
            first = st;
        /* The piece's internal tail is its last appended stage. */
        prev = (int)p->nst - 1;
        if (!f[n])
            break;
        ++n; /* skip '|' */
    }
    return first;
}

/* --- evaluation ---------------------------------------------------------
 * Results collect into out[] (at most JQ_MAX_RESULTS; a fan-out cannot
 * exceed the node count). Single-result helpers return the node or -1. */

static inline unsigned jq_streql(const jq_ctx *c, unsigned off, unsigned len,
                                 const char *s, unsigned slen)
{
    unsigned i;

    if (len != slen)
        return 0;
    for (i = 0; i < len; ++i) {
        if (c->text[off + i] != (uint8_t)s[i])
            return 0;
    }
    return 1;
}

/* Find an object's member by key; returns the member index or -1. */
static inline int jq_lookup(const jq_ctx *c, int obj, const char *key,
                            unsigned klen)
{
    int m;

    if (c->node[obj].type != JQ_OBJ)
        return -1;
    m = c->node[obj].a == JQ_NONE ? -1 : (int)c->node[obj].a;
    while (m >= 0) {
        if (jq_streql(c, c->node[m].a, c->node[m].b, key, klen))
            return m;
        m = c->mnext[m] == JQ_NONE ? -1 : (int)c->mnext[m];
    }
    return -1;
}

/* Apply one non-pipe stage to every node in `in[0..nin)`; append results.
 * Returns 0 ok, -1 with c->err set. `tmp` scratch nodes are pool
 * allocated by the caller stage (KEYS builds an array). */
static inline int jq_apply(jq_ctx *c, jq_prog *p, int stage,
                           const uint16_t *in, unsigned nin, uint16_t *out,
                           unsigned *nout)
{
    unsigned op = p->st[stage].op;

    if (op == JQ_IDENT) {
        unsigned i;

        for (i = 0; i < nin; ++i) {
            if (*nout >= JQ_MAX_RESULTS) {
                jq_fail(c, "too many results");
                return -1;
            }
            out[(*nout)++] = in[i];
        }
        return 0;
    }
    if (op == JQ_KEY) {
        unsigned i;
        const char *key = p->names + p->st[stage].arg;
        unsigned klen = p->st[stage].len;

        for (i = 0; i < nin; ++i) {
            int m;

            if (c->node[in[i]].type != JQ_OBJ) {
                jq_fail(c, "cannot index non-object with a field");
                return -1;
            }
            if (*nout >= JQ_MAX_RESULTS) {
                jq_fail(c, "too many results");
                return -1;
            }
            m = jq_lookup(c, in[i], key, klen);
            if (m < 0) {
                /* Missing key yields null (a fresh null node). */
                int z = jq_new(c, JQ_NULL);

                if (z < 0) {
                    jq_fail(c, "too many nodes");
                    return -1;
                }
                out[(*nout)++] = z;
            } else {
                out[(*nout)++] = (int)c->mval[m];
            }
        }
        return 0;
    }
    if (op == JQ_INDEX) {
        unsigned i;
        unsigned n = p->st[stage].arg;

        for (i = 0; i < nin; ++i) {
            int kid;
            unsigned k;

            if (c->node[in[i]].type != JQ_ARR) {
                jq_fail(c, "cannot index non-array with a number");
                return -1;
            }
            if (*nout >= JQ_MAX_RESULTS) {
                jq_fail(c, "too many results");
                return -1;
            }
            kid = c->node[in[i]].a == JQ_NONE ? -1
                                              : (int)c->node[in[i]].a;
            for (k = 0; kid >= 0 && k < n; ++k)
                kid = c->mnext[kid] == JQ_NONE ? -1 : (int)c->mnext[kid];
            if (kid < 0) {
                int z = jq_new(c, JQ_NULL);

                if (z < 0) {
                    jq_fail(c, "too many nodes");
                    return -1;
                }
                out[(*nout)++] = z;
            } else {
                out[(*nout)++] = kid;
            }
        }
        return 0;
    }
    if (op == JQ_EACH) {
        unsigned i;

        for (i = 0; i < nin; ++i) {
            int kid;

            if (c->node[in[i]].type != JQ_ARR) {
                jq_fail(c, "cannot iterate a non-array");
                return -1;
            }
            kid = c->node[in[i]].a == JQ_NONE ? -1
                                              : (int)c->node[in[i]].a;
            while (kid >= 0) {
                if (*nout >= JQ_MAX_RESULTS) {
                    jq_fail(c, "too many results");
                    return -1;
                }
                out[(*nout)++] = kid;
                kid = c->mnext[kid] == JQ_NONE ? -1 : (int)c->mnext[kid];
            }
        }
        return 0;
    }
    if (op == JQ_KEYS) {
        unsigned i;

        for (i = 0; i < nin; ++i) {
            int arr, last = -1, m;
            unsigned count = 0;

            if (c->node[in[i]].type != JQ_OBJ &&
                c->node[in[i]].type != JQ_ARR) {
                jq_fail(c, "keys needs an object or array");
                return -1;
            }
            arr = jq_new(c, JQ_ARR);
            if (arr < 0) {
                jq_fail(c, "too many nodes");
                return -1;
            }
            c->node[arr].a = JQ_NONE;
            if (c->node[in[i]].type == JQ_OBJ) {
                /* Insertion-sort the member indices by key bytes
                 * (ctx sort scratch, never the chain buffers). */
                uint16_t *order = c->sbuf;
                unsigned no = 0, a, b;

                for (m = c->node[in[i]].a == JQ_NONE
                             ? -1
                             : (int)c->node[in[i]].a;
                     m >= 0;
                     m = c->mnext[m] == JQ_NONE ? -1 : (int)c->mnext[m])
                    order[no++] = m;
                for (a = 1; a < no; ++a) {
                    int t = order[a];

                    b = a;
                    while (b > 0) {
                        int x = order[b - 1];
                        unsigned xi = 0;
                        unsigned xl = c->node[x].b;
                        unsigned tl = c->node[t].b;
                        unsigned n = xl < tl ? xl : tl;
                        int cmp = 0;

                        while (xi < n) {
                            uint8_t xc = c->text[c->node[x].a + xi];
                            uint8_t tc = c->text[c->node[t].a + xi];

                            if (xc != tc) {
                                cmp = xc < tc ? -1 : 1;
                                break;
                            }
                            ++xi;
                        }
                        if (!cmp && xl != tl)
                            cmp = xl < tl ? -1 : 1;
                        if (cmp <= 0)
                            break;
                        order[b] = order[b - 1];
                        --b;
                    }
                    order[b] = t;
                }
                for (a = 0; a < no; ++a) {
                    int m = order[a];
                    int sn = jq_new(c, JQ_STR);

                    if (sn < 0) {
                        jq_fail(c, "too many nodes");
                        return -1;
                    }
                    /* Alias the key slice (keys are immutable). */
                    c->node[sn].a = c->node[m].a;
                    c->node[sn].b = c->node[m].b;
                    if (last < 0)
                        c->node[arr].a = (uint16_t)sn;
                    else
                        c->mnext[last] = (uint16_t)sn;
                    last = sn;
                    ++count;
                }
            } else {
                /* Array keys: 0..count-1 as numbers. */
                int kid = c->node[in[i]].a == JQ_NONE
                              ? -1
                              : (int)c->node[in[i]].a;
                unsigned idx = 0;

                while (kid >= 0) {
                    int s = jq_new(c, JQ_INT);

                    if (s < 0) {
                        jq_fail(c, "too many nodes");
                        return -1;
                    }
                    c->node[s].a = (uint16_t)idx;
                    if (last < 0)
                        c->node[arr].a = (uint16_t)s;
                    else
                        c->mnext[last] = (uint16_t)s;
                    last = s;
                    ++count;
                    ++idx;
                    kid = c->mnext[kid] == JQ_NONE ? -1 : (int)c->mnext[kid];
                }
            }
            c->node[arr].b = (uint16_t)count;
            if (*nout >= JQ_MAX_RESULTS) {
                jq_fail(c, "too many results");
                return -1;
            }
            out[(*nout)++] = arr;
        }
        return 0;
    }
    /* JQ_LENGTH */
    {
        unsigned i;

        for (i = 0; i < nin; ++i) {
            unsigned v;
            int s;

            if (c->node[in[i]].type == JQ_STR)
                v = c->node[in[i]].b;
            else if (c->node[in[i]].type == JQ_ARR ||
                     c->node[in[i]].type == JQ_OBJ)
                v = c->node[in[i]].b;
            else if (c->node[in[i]].type == JQ_NULL)
                v = 0;
            else {
                jq_fail(c, "length of a number or boolean");
                return -1;
            }
            if (v > 0xFFFFu) {
                jq_fail(c, "length too long");
                return -1;
            }
            s = jq_new(c, JQ_INT);
            if (s < 0) {
                jq_fail(c, "too many nodes");
                return -1;
            }
            /* JQ_INT carries the value directly; no lexeme needed. */
            c->node[s].a = (uint16_t)v;
            if (*nout >= JQ_MAX_RESULTS) {
                jq_fail(c, "too many results");
                return -1;
            }
            out[(*nout)++] = s;
        }
        return 0;
    }
}

/* Run the whole chain: stage results feed the next stage (double
 * buffered in the ctx scratch). Returns the result count or -1. */
static inline int jq_run_chain(jq_ctx *c, jq_prog *p, int first, int root,
                               uint16_t *out)
{
    uint16_t *cur = c->xbuf, *nxt = c->ybuf;
    unsigned ncur = 1, nnxt;
    int st;

    cur[0] = (uint16_t)root;
    for (st = first; st >= 0; st = p->next[st] == JQ_NONE
                                          ? -1
                                          : (int)p->next[st]) {
        nnxt = 0;
        if (jq_apply(c, p, st, cur, ncur, nxt, &nnxt) < 0)
            return -1;
        {
            uint16_t *t = cur;

            cur = nxt;
            nxt = t;
            ncur = nnxt;
        }
        if (!ncur)
            break;
    }
    {
        unsigned i;

        for (i = 0; i < ncur; ++i)
            out[i] = cur[i];
    }
    return (int)ncur;
}

/* One-shot: parse filter, run from root, collect results. */
static inline int jq_query(jq_ctx *c, int root, const char *filter,
                           uint16_t *out)
{
    jq_prog p;
    int first;

    first = jq_parse_filter(c, &p, filter);
    if (first < 0)
        return -1;
    return jq_run_chain(c, &p, first, root, out);
}

/* --- printing ---------------------------------------------------------- */

typedef void jq_emit_fn(void *ctx, char ch);

static inline void jq_emit_str(jq_emit_fn *emit, void *ectx, const char *s)
{
    while (*s)
        emit(ectx, *s++);
}

/* Print one string value with JSON escapes (nested strings are always
 * quoted, even under -r). */
static inline void jq_print_quoted(const jq_ctx *c, unsigned off, unsigned len,
                                   jq_emit_fn *emit, void *ectx)
{
    static const char hx[] = "0123456789abcdef";
    unsigned i;

    emit(ectx, '"');
    for (i = 0; i < len; ++i) {
        uint8_t ch = c->text[off + i];

        if (ch == '"')
            jq_emit_str(emit, ectx, "\\\"");
        else if (ch == '\\')
            jq_emit_str(emit, ectx, "\\\\");
        else if (ch == '\n')
            jq_emit_str(emit, ectx, "\\n");
        else if (ch == '\t')
            jq_emit_str(emit, ectx, "\\t");
        else if (ch == '\r')
            jq_emit_str(emit, ectx, "\\r");
        else if (ch == '\b')
            jq_emit_str(emit, ectx, "\\b");
        else if (ch == '\f')
            jq_emit_str(emit, ectx, "\\f");
        else if (ch < 0x20u) {
            jq_emit_str(emit, ectx, "\\u00");
            emit(ectx, hx[(ch >> 4) & 15u]);
            emit(ectx, hx[ch & 15u]);
        } else {
            emit(ectx, (char)ch);
        }
    }
    emit(ectx, '"');
}

static inline void jq_indent(jq_emit_fn *emit, void *ectx, unsigned depth,
                             int pretty)
{
    unsigned i;

    if (!pretty)
        return;
    emit(ectx, '\n');
    for (i = 0; i < depth; ++i) {
        emit(ectx, ' ');
        emit(ectx, ' ');
    }
}

/* Print one node. pretty: newlines + 2-space indent; compact: minimal. */
static inline void jq_print(const jq_ctx *c, int node, int pretty, int depth,
                            jq_emit_fn *emit, void *ectx)
{
    unsigned t = c->node[node].type;

    if (t == JQ_NULL)
        jq_emit_str(emit, ectx, "null");
    else if (t == JQ_TRUE)
        jq_emit_str(emit, ectx, "true");
    else if (t == JQ_FALSE)
        jq_emit_str(emit, ectx, "false");
    else if (t == JQ_INT) {
        /* Small integer: format locally (short-lived stack buffer). */
        char tmp[8];
        unsigned v = c->node[node].a, n = 0, d = 1;

        while (v >= 10u) {
            v /= 10u;
            d *= 10u;
        }
        while (d) {
            tmp[n++] = (char)('0' + (c->node[node].a / d) % 10u);
            d /= 10u;
        }
        tmp[n] = 0;
        jq_emit_str(emit, ectx, tmp);
    } else if (t == JQ_NUM || t == JQ_STR) {
        unsigned i;

        if (t == JQ_STR)
            jq_print_quoted(c, c->node[node].a, c->node[node].b, emit, ectx);
        else
            for (i = 0; i < c->node[node].b; ++i)
                emit(ectx, (char)c->text[c->node[node].a + i]);
    } else if (t == JQ_ARR) {
        int kid = c->node[node].a == JQ_NONE ? -1
                                             : (int)c->node[node].a;
        unsigned n = 0;

        emit(ectx, '[');
        while (kid >= 0) {
            if (n++)
                emit(ectx, ',');
            jq_indent(emit, ectx, (unsigned)depth + 1u, pretty);
            if (depth + 1 < 32)
                jq_print(c, kid, pretty, depth + 1, emit, ectx);
            kid = c->mnext[kid] == JQ_NONE ? -1 : (int)c->mnext[kid];
        }
        if (n)
            jq_indent(emit, ectx, (unsigned)depth, pretty);
        emit(ectx, ']');
    } else if (t == JQ_OBJ) {
        int m = c->node[node].a == JQ_NONE ? -1 : (int)c->node[node].a;
        unsigned n = 0;

        emit(ectx, '{');
        while (m >= 0) {
            if (n++)
                emit(ectx, ',');
            jq_indent(emit, ectx, (unsigned)depth + 1u, pretty);
            jq_print_quoted(c, c->node[m].a, c->node[m].b, emit, ectx);
            emit(ectx, ':');
            if (pretty)
                emit(ectx, ' ');
            if (depth + 1 < 32)
                jq_print(c, (int)c->mval[m], pretty, depth + 1, emit, ectx);
            m = c->mnext[m] == JQ_NONE ? -1 : (int)c->mnext[m];
        }
        if (n)
            jq_indent(emit, ectx, (unsigned)depth, pretty);
        emit(ectx, '}');
    } else {
        /* Member nodes never print directly (values do). */
        jq_emit_str(emit, ectx, "null");
    }
}

#endif /* JQ_CORE_H */
