/* bc_core.h -- tiny interactive calculator core (A2-649).
 *
 * Pure C99, no libc beyond <stdint.h>: the same file compiles for the
 * 6502 target and the host unit test. A decimal calculator over int32
 * mantissas with an explicit per-number scale (value = m / 10^sc):
 *
 * - +, -, *, /, %, ^ (right-assoc), unary minus, parentheses;
 * - `scale` (0-9 fractional digits), `ibase`/`obase` (bases 2-16);
 * - single-letter variables a-z plus the three specials as rvalues;
 * - `name = expr` assignment statements (silent) and bare expressions
 *   (printed); `;` and newlines separate statements.
 *
 * Overflow (int32 range), divide-by-zero, bad scale/base, negative or
 * fractional exponents, non-integer `%`, syntax errors and over-long
 * lines are clean errors, never wraps or crashes. 64-bit intermediates
 * appear only in mul/div/pow (cold, per-keystroke code -- interactive
 * use, not a per-sample hot loop).
 */
#ifndef BC_CORE_H
#define BC_CORE_H

#include <stdint.h>

#define BC_MAX_SCALE 9
#define BC_MAX_BASE 16
#define BC_MIN_BASE 2
#define BC_LINE_MAX 512

/* powers of ten 0..9 (10^9 fits int32; 10^10 does not). */
static const int32_t bc_pow10[10] = {
    1L, 10L, 100L, 1000L, 10000L, 100000L, 1000000L, 10000000L, 100000000L,
    1000000000L
};

typedef struct {
    int32_t m;   /* mantissa */
    uint8_t sc;  /* fractional decimal digits: value = m / 10^sc */
} bc_num;

typedef struct {
    bc_num var[26];    /* a..z */
    unsigned scale;    /* result fractional digits */
    unsigned ibase;    /* input base */
    unsigned obase;    /* output base */
    char err[96];
} bc_ctx;

static inline void bc_fail(bc_ctx *c, const char *msg)
{
    unsigned i = 0;

    while (msg[i] && i + 1 < sizeof c->err) {
        c->err[i] = msg[i];
        ++i;
    }
    c->err[i] = '\0';
}

static inline void bc_init(bc_ctx *c)
{
    unsigned i;

    for (i = 0; i < 26; ++i) {
        c->var[i].m = 0;
        c->var[i].sc = 0;
    }
    c->scale = 0;
    c->ibase = 10;
    c->obase = 10;
    c->err[0] = '\0';
}

/* Rescale a mantissa from sa to sb decimals (truncate, never round).
 * Fails on int32 overflow. */
static inline int bc_rescale(bc_ctx *c, int32_t m, unsigned sa, unsigned sb,
                             int32_t *out)
{
    int64_t v = m;

    if (sa < sb)
        v *= (int64_t)bc_pow10[sb - sa];
    else if (sa > sb)
        v /= (int64_t)bc_pow10[sa - sb];
    if (v > 2147483647LL || v < -2147483648LL) {
        bc_fail(c, "overflow");
        return -1;
    }
    *out = (int32_t)v;
    return 0;
}

static inline int bc_add(bc_ctx *c, bc_num a, bc_num b, bc_num *r)
{
    unsigned s = a.sc > b.sc ? a.sc : b.sc;
    int32_t x, y;
    int64_t v;

    if (bc_rescale(c, a.m, a.sc, s, &x) < 0)
        return -1;
    if (bc_rescale(c, b.m, b.sc, s, &y) < 0)
        return -1;
    v = (int64_t)x + (int64_t)y;
    if (v > 2147483647LL || v < -2147483648LL) {
        bc_fail(c, "overflow");
        return -1;
    }
    r->m = (int32_t)v;
    r->sc = (uint8_t)s;
    return 0;
}

static inline int bc_sub(bc_ctx *c, bc_num a, bc_num b, bc_num *r)
{
    b.m = -b.m;
    return bc_add(c, a, b, r);
}

/* Multiply with full product scale, then truncate to BC_MAX_SCALE. */
static inline int bc_mul(bc_ctx *c, bc_num a, bc_num b, bc_num *r)
{
    unsigned s = a.sc + b.sc;
    int64_t v = (int64_t)a.m * (int64_t)b.m;

    if (s > BC_MAX_SCALE)
        v /= (int64_t)bc_pow10[s - BC_MAX_SCALE];
    if (v > 2147483647LL || v < -2147483648LL) {
        bc_fail(c, "overflow");
        return -1;
    }
    r->m = (int32_t)v;
    r->sc = (uint8_t)(s > BC_MAX_SCALE ? BC_MAX_SCALE : s);
    return 0;
}

/* Divide: quotient at the context's scale (truncated, like bc). */
static inline int bc_div(bc_ctx *c, bc_num a, bc_num b, bc_num *r)
{
    int64_t num, den;
    unsigned s = c->scale > BC_MAX_SCALE ? BC_MAX_SCALE : c->scale;

    if (b.m == 0) {
        bc_fail(c, "divide by zero");
        return -1;
    }
    /* a/b at s decimals: (a.m * 10^(s + b.sc - a.sc)) / b.m. */
    {
        int e = (int)s + (int)b.sc - (int)a.sc;

        if (e < 0) {
            num = a.m;
            den = (int64_t)b.m * (int64_t)bc_pow10[-e];
        } else {
            num = (int64_t)a.m * (int64_t)bc_pow10[e];
            den = b.m;
        }
    }
    {
        int64_t v = num / den;

        if (v > 2147483647LL || v < -2147483648LL) {
            bc_fail(c, "overflow");
            return -1;
        }
        r->m = (int32_t)v;
        r->sc = (uint8_t)s;
    }
    return 0;
}

/* Remainder: both sides must be integers (scale 0 after alignment). */
static inline int bc_mod(bc_ctx *c, bc_num a, bc_num b, bc_num *r)
{
    if (b.m == 0) {
        bc_fail(c, "divide by zero");
        return -1;
    }
    if (a.sc != 0 || b.sc != 0) {
        bc_fail(c, "non-integer %");
        return -1;
    }
    r->m = a.m % b.m;
    r->sc = 0;
    return 0;
}

/* Power: non-negative integer exponent; scale capped at BC_MAX_SCALE. */
static inline int bc_pow(bc_ctx *c, bc_num a, bc_num e, bc_num *r)
{
    bc_num acc;
    long n;

    if (e.sc != 0 || e.m < 0) {
        bc_fail(c, "bad exponent");
        return -1;
    }
    n = (long)e.m;
    acc.m = 1;
    acc.sc = 0;
    while (n > 0) {
        if (n & 1L) {
            if (bc_mul(c, acc, a, &acc) < 0)
                return -1;
        }
        n >>= 1;
        if (n) {
            if (bc_mul(c, a, a, &a) < 0)
                return -1;
        }
    }
    *r = acc;
    return 0;
}

/* --- lexer ------------------------------------------------------------- */

enum {
    BC_T_END = 0,
    BC_T_NUM,
    BC_T_NAME,   /* single a-z variable, or scale/ibase/obase */
    BC_T_OP,     /* + - * / % ^ ( ) = ; */
    BC_T_BAD
};

typedef struct {
    const char *p;
    int type;
    int32_t val;     /* NUM: mantissa; NAME: 0-25 var or 26/27/28 special */
    unsigned sc;     /* NUM: fractional digits read */
    char op;         /* OP: the character */
} bc_tok;

typedef struct {
    bc_ctx *ctx;
    const char *p;
    bc_tok tok;
    unsigned depth; /* paren nesting (bounded: the 6502 HW stack is 256 B) */
} bc_parse;

/* Measured on 65C02 (mos-sim --cmos): depth 12 parses+prints, depth 14
 * corrupts the HW stack (wild jump). Cap validated with the real
 * run_line frame (514 B stmt buffer) live. */
#define BC_MAX_DEPTH 12u

static inline unsigned bc_digval(char ch)
{
    if (ch >= '0' && ch <= '9')
        return (unsigned)(ch - '0');
    if (ch >= 'a' && ch <= 'z')
        return (unsigned)(ch - 'a' + 10);
    if (ch >= 'A' && ch <= 'Z')
        return (unsigned)(ch - 'A' + 10);
    return 99u;
}

static inline int bc_kw(const char *p, const char *want)
{
    /* Case-insensitive 5-letter keyword match. */
    unsigned i;

    for (i = 0; i < 5; ++i) {
        char a = p[i];

        if (a >= 'A' && a <= 'Z')
            a = (char)(a - 'A' + 'a');
        if (a != want[i])
            return 0;
    }
    return 1;
}

static inline void bc_next(bc_parse *ps)
{
    /* Token classes, resolved in order: end-of-statement; the specials
     * scale/ibase/obase; a single lowercase letter (always a variable,
     * even if it is a valid digit); a number (an alnum run that is all
     * valid ibase digits, with an optional fraction); anything else is
     * an error. */
    const char *p = ps->p;

    while (*p == ' ' || *p == '\t')
        ++p;
    if (*p == '\0' || *p == '\n' || *p == ';') {
        ps->tok.type = BC_T_END;
        ps->p = (*p == '\0') ? p : p + 1;
        return;
    }
    if (((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) {
        const char *q = p;

        while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
               (*q >= '0' && *q <= '9'))
            ++q;
        if (q - p == 5 && bc_kw(p, "scale")) {
            ps->tok.type = BC_T_NAME;
            ps->tok.val = 26;
            ps->p = q;
            return;
        }
        if (q - p == 5 && bc_kw(p, "ibase")) {
            ps->tok.type = BC_T_NAME;
            ps->tok.val = 27;
            ps->p = q;
            return;
        }
        if (q - p == 5 && bc_kw(p, "obase")) {
            ps->tok.type = BC_T_NAME;
            ps->tok.val = 28;
            ps->p = q;
            return;
        }
        if (q - p == 1 && *p >= 'a' && *p <= 'z') {
            ps->tok.type = BC_T_NAME;
            ps->tok.val = (int32_t)(*p - 'a');
            ps->p = q;
            return;
        }
        {
            /* Number iff every char is a valid digit. */
            unsigned base = ps->ctx->ibase;
            const char *r;
            int alldig = 1;

            for (r = p; r < q; ++r) {
                if (bc_digval(*r) >= base) {
                    alldig = 0;
                    break;
                }
            }
            if (alldig) {
                /* An all-valid run: parse its value below. ps->p is still
                 * at the run start. */
                goto nondec;
            }
        }
        ps->tok.type = BC_T_BAD;
        ps->p = p;
        return;
    }
    if (ps->ctx->ibase == 10 &&
        ((*p >= '0' && *p <= '9') ||
         (*p == '.' && p[1] >= '0' && p[1] <= '9'))) {
        /* Decimal number: digits, one dot, bounded fraction. Only taken
         * when ibase is 10; other bases go to nondec below. */
        int64_t ip = 0, fp = 0;
        unsigned fs = 0;
        int any = 0;
        int64_t m;
        unsigned k;

        while (*p >= '0' && *p <= '9') {
            if (ip > 2147483647LL) {
                ps->tok.type = BC_T_BAD;
                ps->p = p;
                return;
            }
            ip = ip * 10 + (int64_t)(*p - '0');
            ++p;
            any = 1;
        }
        if (*p == '.') {
            ++p;
            while (*p >= '0' && *p <= '9' && fs < BC_MAX_SCALE) {
                fp = fp * 10 + (int64_t)(*p - '0');
                ++p;
                ++fs;
                any = 1;
            }
            while (*p >= '0' && *p <= '9')
                ++p; /* beyond the cap: dropped, documented */
        }
        if (!any) {
            ps->tok.type = BC_T_BAD;
            ps->p = p;
            return;
        }
        /* Natural scale: the literal keeps its written precision (up to
         * the 9-digit cap above). Plain integers are always scale 0,
         * which is also what ibase/obase/scale assignments require. */
        m = ip;
        for (k = 0; k < fs; ++k) {
            if (m > 214748364L) {
                ps->tok.type = BC_T_BAD;
                ps->p = p;
                return;
            }
            m *= 10;
        }
        if (m > 2147483647LL - fp) {
            ps->tok.type = BC_T_BAD;
            ps->p = p;
            return;
        }
        m += fp;
        ps->tok.type = BC_T_NUM;
        ps->tok.val = (int32_t)m;
        ps->tok.sc = (uint8_t)fs;
        ps->p = p;
        return;
    }
    if (*p == '.') {
        /* Lone dot (not followed by a digit): not a number. */
        ps->tok.type = BC_T_BAD;
        ps->p = p;
        return;
    }
    if (ps->ctx->ibase != 10 && bc_digval(*p) < ps->ctx->ibase) {
        /* Digit-led non-decimal number (ibase != 10); base 10 never gets
         * here (decimal scanner above). */
        goto nondec;
    }
    if (*p == '+' || *p == '-' || *p == '*' || *p == '/' || *p == '%' ||
        *p == '^' || *p == '(' || *p == ')' || *p == '=') {
        ps->tok.type = BC_T_OP;
        ps->tok.op = *p;
        ps->p = p + 1;
        return;
    }
    ps->tok.type = BC_T_BAD;
    ps->p = p;
    return;
    /* Non-decimal number: all callers guarantee at least one valid digit
     * at ps->p. Starts scanning there. */
nondec:
    {
        unsigned base = ps->ctx->ibase;
        {
            /* Note: p (not ps->p) is the whitespace-skipped cursor here;
             * both goto sites jump after skipping spaces. */
            const char *q = p;
            int64_t ip = 0, fp = 0;
            unsigned fs = 0;
            int64_t m, bpow = 1;
            unsigned k;

            if (bc_digval(*q) >= base) {
                ps->tok.type = BC_T_BAD;
                ps->p = ps->p;
                return;
            }
            while (bc_digval(*q) < base) {
                unsigned d = bc_digval(*q);

                if (ip > (9223372036854775807LL - (int64_t)d) / (int64_t)base) {
                    ps->tok.type = BC_T_BAD;
                    ps->p = ps->p;
                    return;
                }
                ip = ip * (int64_t)base + (int64_t)d;
                ++q;
            }
            p = q;
            if (*p == '.') {
                const char *f = p + 1;

                while (bc_digval(*f) < base && fs < 4u) {
                    fp = fp * (int64_t)base + (int64_t)bc_digval(*f);
                    ++f;
                    ++fs;
                }
                while (bc_digval(*f) < base)
                    ++f;
                p = f;
            }
            /* Natural scale: the literal keeps its written fraction
             * digits (no padding to the context scale). */
            for (k = 0; k < fs; ++k)
                bpow *= (int64_t)base;
            if (ip > 2147483647LL) {
                ps->tok.type = BC_T_BAD;
                ps->p = ps->p;
                return;
            }
            m = ip;
            for (k = 0; k < fs; ++k) {
                if (m > 214748364L) {
                    ps->tok.type = BC_T_BAD;
                    ps->p = ps->p;
                    return;
                }
                m *= 10;
            }
            m += fp * (int64_t)bc_pow10[fs] / bpow;
            if (m > 2147483647LL || m < -2147483648LL) {
                ps->tok.type = BC_T_BAD;
                ps->p = ps->p;
                return;
            }
            ps->tok.type = BC_T_NUM;
            ps->tok.val = (int32_t)m;
            ps->tok.sc = (uint8_t)fs;
            ps->p = p;
            return;
        }
    }
}

/* --- recursive descent ------------------------------------------------ */

static inline int bc_expr(bc_parse *ps, bc_num *out);

static inline int bc_primary(bc_parse *ps, bc_num *out)
{
    if (ps->tok.type == BC_T_NUM) {
        out->m = ps->tok.val;
        out->sc = (uint8_t)ps->tok.sc;
        bc_next(ps);
        return 0;
    }
    if (ps->tok.type == BC_T_NAME) {
        int v = ps->tok.val;

        bc_next(ps);
        if (v < 26) {
            *out = ps->ctx->var[v];
        } else if (v == 26) {
            out->m = (int32_t)ps->ctx->scale;
            out->sc = 0;
        } else if (v == 27) {
            out->m = (int32_t)ps->ctx->ibase;
            out->sc = 0;
        } else {
            out->m = (int32_t)ps->ctx->obase;
            out->sc = 0;
        }
        return 0;
    }
    if (ps->tok.type == BC_T_OP && ps->tok.op == '(') {
        if (++ps->depth > BC_MAX_DEPTH) {
            bc_fail(ps->ctx, "too deeply nested");
            return -1;
        }
        bc_next(ps);
        if (bc_expr(ps, out) < 0)
            return -1;
        if (ps->tok.type != BC_T_OP || ps->tok.op != ')') {
            bc_fail(ps->ctx, "missing )");
            return -1;
        }
        --ps->depth;
        bc_next(ps);
        return 0;
    }
    bc_fail(ps->ctx, "bad expression");
    return -1;
}

static inline int bc_unary(bc_parse *ps, bc_num *out);

static inline int bc_power(bc_parse *ps, bc_num *out)
{
    if (bc_primary(ps, out) < 0)
        return -1;
    if (ps->tok.type == BC_T_OP && ps->tok.op == '^') {
        bc_num e;

        bc_next(ps);
        /* Right-associative: the exponent is a unary (so 2^-3 parses). */
        if (bc_unary(ps, &e) < 0)
            return -1;
        if (bc_pow(ps->ctx, *out, e, out) < 0)
            return -1;
    }
    return 0;
}

static inline int bc_unary(bc_parse *ps, bc_num *out)
{
    if (ps->tok.type == BC_T_OP && ps->tok.op == '-') {
        bc_next(ps);
        if (bc_unary(ps, out) < 0)
            return -1;
        out->m = -out->m;
        return 0;
    }
    return bc_power(ps, out);
}

static inline int bc_term(bc_parse *ps, bc_num *out)
{
    if (bc_unary(ps, out) < 0)
        return -1;
    for (;;) {
        bc_num r, q;
        char op;

        if (ps->tok.type != BC_T_OP || (ps->tok.op != '*' &&
                                        ps->tok.op != '/' && ps->tok.op != '%'))
            return 0;
        op = ps->tok.op;
        bc_next(ps);
        if (bc_unary(ps, &r) < 0)
            return -1;
        q = *out;
        if (op == '*') {
            if (bc_mul(ps->ctx, q, r, out) < 0)
                return -1;
        } else if (op == '/') {
            if (bc_div(ps->ctx, q, r, out) < 0)
                return -1;
        } else {
            if (bc_mod(ps->ctx, q, r, out) < 0)
                return -1;
        }
    }
}

static inline int bc_expr(bc_parse *ps, bc_num *out)
{
    if (bc_term(ps, out) < 0)
        return -1;
    for (;;) {
        bc_num r, q;
        char op;

        if (ps->tok.type != BC_T_OP || (ps->tok.op != '+' && ps->tok.op != '-'))
            return 0;
        op = ps->tok.op;
        bc_next(ps);
        if (bc_term(ps, &r) < 0)
            return -1;
        q = *out;
        if (op == '+') {
            if (bc_add(ps->ctx, q, r, out) < 0)
                return -1;
        } else {
            if (bc_sub(ps->ctx, q, r, out) < 0)
                return -1;
        }
    }
}

/* One statement: `name = expr` assigns (silently), anything else evaluates
 * into *out with *is_expr set. Takes the statement at ps->p (unlexed) and
 * primes the lexer itself. Returns 0 ok, -1 on syntax/semantic error. */
static inline int bc_stmt(bc_parse *ps, bc_num *out, int *is_expr)
{
    /* Lookahead for assignment: identifier then '='. Leading whitespace
     * is skipped first (statements after ';' often start with a space). */
    const char *p = ps->p;

    ps->depth = 0;
    char name[8];
    unsigned n = 0;

    while (*p == ' ' || *p == '\t')
        ++p;

    while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) {
        if (n < sizeof name - 1)
            name[n++] = *p;
        ++p;
    }
    name[n] = 0;
    while (*p == ' ' || *p == '\t')
        ++p;
    if (n >= 1 && n <= 5 && *p == '=') {
        /* Assignment. Which name? */
        int v = -1;
        static const char s_scale[] = "scale";
        static const char s_ibase[] = "ibase";
        static const char s_obase[] = "obase";

        /* Variables are lowercase a-z only (uppercase is never a
         * variable: in bases > 10 it may be a digit). */
        if (n == 1 && name[0] >= 'a' && name[0] <= 'z')
            v = name[0] - 'a';
        else if (n == 5) {
            const char *want = 0;
            int k, is_s = 1, is_i = 1, is_o = 1;

            for (k = 0; k < 5; ++k) {
                char ch = name[k];

                if (ch >= 'A' && ch <= 'Z')
                    ch = (char)(ch - 'A' + 'a');
                if (ch != s_scale[k])
                    is_s = 0;
                if (ch != s_ibase[k])
                    is_i = 0;
                if (ch != s_obase[k])
                    is_o = 0;
            }
            if (is_s)
                want = s_scale;
            else if (is_i)
                want = s_ibase;
            else if (is_o)
                want = s_obase;
            if (!want) {
                bc_fail(ps->ctx, "bad assignment target");
                return -1;
            }
            v = want == s_scale ? 26 : (want == s_ibase ? 27 : 28);
        } else {
            bc_fail(ps->ctx, "bad assignment target");
            return -1;
        }
        ps->p = p + 1; /* skip past '=' */
        bc_next(ps);   /* prime: first token of the value */
        {
            bc_num r;

            if (bc_expr(ps, &r) < 0)
                return -1;
            if (v < 26) {
                ps->ctx->var[v] = r;
            } else if (v == 26) {
                if (r.sc != 0 || r.m < 0 || r.m > BC_MAX_SCALE) {
                    bc_fail(ps->ctx, "bad scale");
                    return -1;
                }
                ps->ctx->scale = (unsigned)r.m;
            } else {
                unsigned nb = (unsigned)r.m;

                if (r.sc != 0 || nb < BC_MIN_BASE || nb > BC_MAX_BASE) {
                    bc_fail(ps->ctx, "bad base");
                    return -1;
                }
                if (v == 27)
                    ps->ctx->ibase = nb;
                else
                    ps->ctx->obase = nb;
            }
        }
        *is_expr = 0;
        return 0;
    }
    bc_next(ps); /* prime: first token of the expression */
    if (bc_expr(ps, out) < 0)
        return -1;
    *is_expr = 1;
    return 0;
}

/* --- output -------------------------------------------------------------
 * Exactly `scale` fraction digits (like bc), in the output base. */

typedef void bc_emit_fn(void *ctx, char ch);

static inline void bc_emit_str(bc_emit_fn *emit, void *ectx, const char *s)
{
    while (*s)
        emit(ectx, *s++);
}

static inline void bc_print(bc_ctx *c, bc_num v, bc_emit_fn *emit, void *ectx)
{
    uint32_t mag; /* |mantissa| as unsigned (careful with INT32_MIN) */
    unsigned sc = v.sc > BC_MAX_SCALE ? BC_MAX_SCALE : v.sc;
    unsigned base = c->obase;
    char intbuf[36];
    char frac[BC_MAX_SCALE + 1];
    int ni = 0, fi = 0, i;
    unsigned fsc;

    if (v.m < 0) {
        emit(ectx, '-');
        mag = (uint32_t)(-(int64_t)v.m);
    } else {
        mag = (uint32_t)v.m;
    }
    {
        /* Split into integer and fraction parts at the number's own
         * scale (bc prints every stored fraction digit). */
        uint32_t div = 1, k;
        uint32_t ip, fp;

        for (k = 0; k < sc; ++k)
            div *= 10u;
        ip = mag / div;
        fp = mag % div;
        /* Integer part in the output base.  A2-1779: base-10 fast path
         * with /100 pair-table digits (the common case) instead of a
         * uint32 %10//10 per digit. */
        if (!ip) {
            intbuf[ni++] = '0';
        } else if (base == 10u) {
            static const char bc_dec2[201] =
                "00010203040506070809"
                "10111213141516171819"
                "20212223242526272829"
                "30313233343536373839"
                "40414243444546474849"
                "50515253545556575859"
                "60616263646566676869"
                "70717273747576777879"
                "80818283848586878889"
                "90919293949596979899";
            char tmp[20];
            unsigned t = 0;

            while (ip >= 100u) {
                uint32_t q = ip / 100u;
                unsigned r = ip - q * 100u;
                tmp[t++] = bc_dec2[r * 2 + 1];
                tmp[t++] = bc_dec2[r * 2];
                ip = q;
            }
            if (ip >= 10u) {
                tmp[t++] = bc_dec2[ip * 2 + 1];
                tmp[t++] = bc_dec2[ip * 2];
            } else {
                tmp[t++] = (char)('0' + ip);
            }
            while (t--)
                intbuf[ni++] = tmp[t];
        } else {
            char tmp[36];
            unsigned t = 0;

            while (ip) {
                unsigned d = ip % base;

                tmp[t++] = (char)(d < 10u ? '0' + d : 'a' + d - 10u);
                ip /= base;
            }
            while (t--)
                intbuf[ni++] = tmp[t];
        }
        intbuf[ni] = 0;
        /* Fraction: exactly sc decimal digits, then re-based? No: bc
         * prints the fraction digits of the scaled value, converted
         * digit-group by digit-group is wrong; instead convert the
         * fraction as a value: fp/div in the output base needs fp scaled
         * by base^sc... The honest approach: repeated multiply. */
        if (base == 10u) {
            /* A2-1779: decimal fraction digits are exactly fp padded
             * to sc digits -- no per-digit 64-bit multiply/divide. */
            unsigned k;
            for (k = sc; k-- > 0; ) {
                frac[k] = (char)('0' + fp % 10u);
                fp /= 10u;
            }
            fi = sc;
        } else {
            for (fsc = 0; fsc < sc; ++fsc) {
                uint64_t m = (uint64_t)fp * (uint64_t)base;
                unsigned d = (unsigned)(m / div);

                frac[fi++] = (char)(d < 10u ? '0' + d : 'a' + d - 10u);
                fp = (uint32_t)(m % div);
            }
        }
        frac[fi] = 0;
    }
    for (i = 0; intbuf[i]; ++i)
        emit(ectx, intbuf[i]);
    if (sc) {
        emit(ectx, '.');
        bc_emit_str(emit, ectx, frac);
    }
    return;
}

#endif /* BC_CORE_H */
