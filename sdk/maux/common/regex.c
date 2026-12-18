/* POSIX regcomp/regexec for the maux SDK (include/regex.h): a Thompson NFA
 * run as a Pike VM. No recursion anywhere (the 6502 stack is 256 bytes and
 * the C soft stack 2 KiB), and matching time is linear in the subject:
 * O(length x program size), never exponential.
 *
 * Supported: BRE and ERE (REG_EXTENDED); literals, '.', bracket
 * expressions with ranges, negation and [:class:]; ^ $ anchors; * + ? and
 * {m,n} (ERE) / \{m,n\} (BRE); | (ERE) and \| (BRE, GNU extension);
 * groups ( ) / \( \) with submatch offsets; REG_ICASE, REG_NOSUB,
 * REG_NEWLINE.
 * Not supported: back-references (\1-\9: REG_ESUBREG at compile time),
 * equivalence classes [= =] and collating symbols [. .] (REG_ECOLLATE),
 * locales other than C.
 * Semantics: the overall match is POSIX leftmost-longest. Submatch offsets
 * come from the Pike VM's thread priority (earliest alternative, greedy
 * repetition), which can differ from POSIX's subexpression rules in
 * ambiguous patterns -- documented in sdk/maux/POSIX.md.
 * Limits: 255 program instructions after {m,n} expansion (REG_ESPACE),
 * 32 bracket expressions, 9 subexpressions. */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <regex.h>

enum { I_CHAR, I_ANY, I_ANYNL, I_SET, I_BOL, I_EOL, I_SPLIT, I_JMP, I_SAVE, I_MATCH };
enum { T_LIT = 1, T_ANY, T_SET, T_BOL, T_EOL, T_LP, T_RP, T_ALT, T_CAT, T_STAR, T_PLUS, T_QUEST, T_EMPTY };

#define MAXPROG 255
#define MAXTOK 400
#define MAXSET 32

struct inst {
    unsigned char op, arg;      /* char / set index / save slot */
    unsigned char x, y;         /* jump targets */
};

struct prog {
    unsigned char n, nsub, flags, nset, entry;
    unsigned short cap;
    struct inst in[1];          /* cap instructions; nset sets follow (hack) */
};
/* bracket sets live after the instruction array in the same allocation */
#define PROG_SETS(pg) ((unsigned char *)((pg)->in + (pg)->cap))

struct tok {
    unsigned char t, v;
};

static int setadd(unsigned char *s, unsigned c, int icase)
{
    s[c >> 3] |= (unsigned char)(1 << (c & 7));
    if (icase && isalpha(c)) {
        c = islower(c) ? toupper(c) : tolower(c);
        s[c >> 3] |= (unsigned char)(1 << (c & 7));
    }
    return 0;
}

static const struct { const char *name; int (*fn)(int); } classes[] = {
    {"alnum", isalnum}, {"alpha", isalpha}, {"blank", isblank}, {"cntrl", iscntrl},
    {"digit", isdigit}, {"graph", isgraph}, {"lower", islower}, {"print", isprint},
    {"punct", ispunct}, {"space", isspace}, {"upper", isupper}, {"xdigit", isxdigit},
};

/* parse a bracket expression at *pp (just past '['); returns 0 or error */
static int bracket(const char **pp, unsigned char *s, int icase)
{
    const unsigned char *p = (const unsigned char *)*pp;
    int neg = 0, first = 1;
    unsigned c, lo, k;
    memset(s, 0, 32);
    if (*p == '^') {
        neg = 1;
        ++p;
    }
    for (;;) {
        c = *p;
        if (!c)
            return REG_EBRACK;
        if (c == ']' && !first)
            break;
        first = 0;
        if (c == '[' && (p[1] == '=' || p[1] == '.'))
            return REG_ECOLLATE;
        if (c == '[' && p[1] == ':') {
            const unsigned char *e = (const unsigned char *)strchr((const char *)p + 2, ':');
            if (!e || e[1] != ']')
                return REG_ECTYPE;
            for (k = 0; k < sizeof classes / sizeof classes[0]; ++k)
                if ((unsigned)(e - p - 2) == strlen(classes[k].name) && !strncmp((const char *)p + 2, classes[k].name, e - p - 2))
                    break;
            if (k == sizeof classes / sizeof classes[0])
                return REG_ECTYPE;
            for (c = 1; c < 256; ++c)
                if (classes[k].fn((int)c))
                    setadd(s, c, icase);
            p = e + 2;
            continue;
        }
        lo = c;
        ++p;
        if (*p == '-' && p[1] && p[1] != ']') {
            c = p[1];
            if (c < lo)
                return REG_ERANGE;
            for (k = lo; k <= c; ++k)
                setadd(s, k, icase);
            p += 2;
        } else
            setadd(s, lo, icase);
    }
    if (neg)
        for (k = 0; k < 32; ++k)
            s[k] = (unsigned char)~s[k];
    s[0] &= 0xFE;               /* never NUL */
    *pp = (const char *)p + 1;
    return 0;
}

/* token output for lex(): functions, not macros (each macro expansion was
 * dozens of bytes of 6502 code) */
static struct tok *lx_out;
static unsigned lx_n;
static int lx_emit(unsigned char t, unsigned char v)
{
    if (lx_n >= MAXTOK)
        return 1;
    lx_out[lx_n].t = t;
    lx_out[lx_n].v = v;
    ++lx_n;
    return 0;
}

/* tokenize into infix tokens with explicit concatenation; {m,n} expanded */
static int lex(const char *re, int ere, int cflags, struct tok *out, unsigned *nout,
               unsigned char *sets, unsigned *nsetp, unsigned *nsubp)
{
    unsigned depth = 0, atom = 0;   /* atom: index where the last atom starts */
    int prev_atom = 0, err;
    unsigned char c, bset[32];
    const char *p = re;
    int icase = cflags & REG_ICASE;
#define EMIT(T, V) do { if (lx_emit((T), (V))) return REG_ESPACE; } while (0)
#define CATIF() do { if (prev_atom) EMIT(T_CAT, 0); } while (0)
    lx_out = out;
    lx_n = 0;
    while ((c = (unsigned char)*p++) != 0) {
        int esc = 0;
        if (c == '\\') {
            if (!*p)
                return REG_EESCAPE;
            c = (unsigned char)*p++;
            esc = 1;
        }
        /* operators: ERE unescaped, BRE escaped (except '*') */
        if ((ere && !esc && c == '|') || (!ere && esc && c == '|')) {
            if (!prev_atom)         /* empty left operand: matches "" */
                EMIT(T_EMPTY, 0);
            EMIT(T_ALT, 0);
            prev_atom = 0;
            continue;
        }
        if ((ere && !esc && c == '(') || (!ere && esc && c == '(')) {
            CATIF();
            if (*nsubp == 9)
                return REG_ESPACE;
            atom = lx_n;
            EMIT(T_LP, (unsigned char)++(*nsubp));
            ++depth;
            prev_atom = 0;
            continue;
        }
        if ((ere && !esc && c == ')') || (!ere && esc && c == ')')) {
            if (!depth)
                return REG_EPAREN;
            if (!prev_atom)         /* "()" or "(a|)": empty operand */
                EMIT(T_EMPTY, 0);
            {   /* find the matching LP for the {m,lx_n} atom start */
                unsigned i = lx_n, d = 0;
                while (i--) {
                    if (out[i].t == T_RP)
                        ++d;
                    if (out[i].t == T_LP && !d--)
                        break;
                }
                atom = i;
            }
            EMIT(T_RP, 0);
            --depth;
            prev_atom = 1;
            continue;
        }
        if (!esc && c == '*' && (prev_atom)) {
            EMIT(T_STAR, 0);
            continue;
        }
        if (prev_atom && ((ere && !esc && (c == '+' || c == '?')) || (!ere && esc && (c == '+' || c == '?')))) {
            EMIT(c == '+' ? T_PLUS : T_QUEST, 0);
            continue;
        }
        if (prev_atom && ((ere && !esc && c == '{') || (!ere && esc && c == '{'))) {
            unsigned m = 0, mx, alen = lx_n - atom, k, j;
            int unbounded = 0;
            if (!isdigit((unsigned char)*p) && *p != ',')
                return REG_BADBR;   /* {,lx_n} = {0,lx_n} (GNU) */
            while (isdigit((unsigned char)*p))
                m = m * 10 + (unsigned)(*p++ - '0');
            mx = m;
            if (*p == ',') {
                ++p;
                if (isdigit((unsigned char)*p)) {
                    mx = 0;
                    while (isdigit((unsigned char)*p))
                        mx = mx * 10 + (unsigned)(*p++ - '0');
                } else
                    unbounded = 1;
            }
            if (!ere && *p == '\\')
                ++p;
            if (*p++ != '}' || mx < m || m > 255 || mx > 255)
                return REG_BADBR;
            {   /* atom tokens copied out, then re-emitted: m required copies,
                 * then (mx-m) optional ones, or one starred copy */
                struct tok a[64];
                if (alen > 64)
                    return REG_ESPACE;
                memcpy(a, out + atom, alen * sizeof a[0]);
                lx_n = atom;
                if (lx_n && out[lx_n - 1].t == T_CAT)
                    --lx_n;            /* re-emitted below with the copies */
                prev_atom = lx_n > 0 && out[lx_n - 1].t != T_ALT && out[lx_n - 1].t != T_LP;
                if (m == 0 && mx == 0 && !unbounded) {
                    /* x{0}: matches empty */
                    CATIF();
                    EMIT(T_EMPTY, 0);
                    prev_atom = 1;
                    continue;
                }
                for (k = 0; k < (m ? m : 1); ++k) {
                    CATIF();
                    for (j = 0; j < alen; ++j)
                        EMIT(a[j].t, a[j].v);
                    prev_atom = 1;
                    if (m == 0)
                        EMIT(unbounded ? T_STAR : T_QUEST, 0);
                }
                if (m && unbounded)
                    EMIT(T_PLUS, 0);    /* the last required copy repeats: x{2,} = x x+ */
                for (k = (m ? m : 1); k < mx && !unbounded; ++k) {
                    CATIF();
                    for (j = 0; j < alen; ++j)
                        EMIT(a[j].t, a[j].v);
                    EMIT(T_QUEST, 0);
                }
                for (j = 0; j < alen; ++j)
                    if (a[j].t == T_LP && a[j].v)
                        ;   /* copies keep their group number: last copy's offsets win */
            }
            continue;
        }
        /* atoms */
        CATIF();
        atom = lx_n;
        if (!esc && c == '.')
            EMIT(T_ANY, 0);
        else if (!esc && c == '[') {
            if (*nsetp == MAXSET)
                return REG_ESPACE;
            if ((err = bracket(&p, sets ? sets + (size_t)*nsetp * 32 : bset,
                               icase)) != 0)
                return err;
            EMIT(T_SET, (unsigned char)(*nsetp)++);
        } else if (!esc && c == '^' && (ere || lx_n == 0 || out[lx_n - 1].t == T_LP || out[lx_n - 1].t == T_ALT || (lx_n > 1 && out[lx_n - 1].t == T_CAT && (out[lx_n - 2].t == T_LP || out[lx_n - 2].t == T_ALT))))
            EMIT(T_BOL, 0);
        else if (!esc && c == '$' && (ere || !*p || (p[0] == '\\' && (p[1] == ')' || p[1] == '|'))))
            EMIT(T_EOL, 0);
        else if (esc && c >= '1' && c <= '9')
            return REG_ESUBREG;     /* back-references: not supported */
        else if (esc && ere && strchr("^.[$()|*+?{\\", c) == 0)
            EMIT(T_LIT, c);         /* \x for ordinary x: x (undefined in POSIX) */
        else {
            if (icase && isalpha(c)) {     /* case-folded literal: a two-member set */
                if (*nsetp == MAXSET)
                    return REG_ESPACE;
                memset(sets ? sets + (size_t)*nsetp * 32 : bset, 0, 32);
                setadd(sets ? sets + (size_t)*nsetp * 32 : bset, c, 1);
                EMIT(T_SET, (unsigned char)(*nsetp)++);
            } else
                EMIT(T_LIT, c);
        }
        prev_atom = 1;
        if (lx_n && out[lx_n - 1].t == T_CAT)
            atom = lx_n - 1;
        atom = lx_n - 1;
    }
    if (depth)
        return REG_EPAREN;
    if (lx_n && out[lx_n - 1].t == T_ALT)     /* "a|": empty last alternative */
        EMIT(T_EMPTY, 0);
    *nout = lx_n;
    return 0;
#undef EMIT
#undef CATIF
}

static int prec(unsigned char t)
{
    return t == T_ALT ? 1 : t == T_CAT ? 2 : 3;
}

/* Thompson construction over the postfix stream; fragments on a stack.
 * Each fragment: start, and a list of dangling out-pointers (chained
 * through the inst fields themselves: (index<<1)|which). */
static struct prog *cp;            /* program being compiled */
static unsigned short *cpend;      /* dangling exits */
static unsigned cnpend;
static unsigned char *cfstart;
static unsigned short (*cflist)[2];
static unsigned csp;

static int c_new(unsigned char op, unsigned char a, unsigned char x, unsigned char y)
{
    struct inst *i;
    if (cp->n >= cp->cap - 2)
        return -1;
    i = &cp->in[cp->n];
    i->op = op;
    i->arg = a;
    i->x = x;
    i->y = y;
    return cp->n++;
}

static void c_dangle(unsigned char pc, unsigned char which)
{
    cpend[cnpend++] = (unsigned short)((pc << 1) | which);
}

static int c_push(unsigned char start, unsigned short a)
{
    if (csp == 64)
        return 1;
    cfstart[csp] = start;
    cflist[csp][0] = a;
    cflist[csp][1] = (unsigned short)cnpend;
    ++csp;
    return 0;
}

static void c_patch(unsigned f, unsigned char to)
{
    unsigned short k;
    for (k = cflist[f][0]; k < cflist[f][1]; ++k) {
        struct inst *i = &cp->in[cpend[k] >> 1];
        if (cpend[k] & 1)
            i->y = to;
        else
            i->x = to;
    }
}

/* copy fragment f's dangling exits to the end of the list */
static void c_append(unsigned f)
{
    unsigned short k;
    for (k = cflist[f][0]; k < cflist[f][1]; ++k)
        cpend[cnpend++] = cpend[k];
}

/* a one-instruction fragment with one exit */
static int c_one(unsigned char op, unsigned char a)
{
    int pc = c_new(op, a, 0, 0);
    unsigned short s0 = (unsigned short)cnpend;
    if (pc < 0)
        return 1;
    c_dangle((unsigned char)pc, 0);
    return c_push((unsigned char)pc, s0);
}

/* compiler working storage: one allocation, not stack (cc65 limits a
 * frame to 256 bytes; the 6502's stack is a page) */
struct work {
    struct tok in[MAXTOK], ops[64];
    unsigned short pend[MAXPROG * 2];   /* dangling exits: inst*2 + (0=x,1=y) */
    unsigned char fstart[64];
    unsigned short flist[64][2];        /* per fragment: range in pend[] */
};

int regcomp(regex_t *re, const char *pattern, int cflags)
{
    struct work *w;
    struct tok *in, *post, *ops;
    unsigned nin, npost = 0, nops = 0, i, cap, nset = 0, nsub = 0;
    struct prog *pg = 0;
    unsigned short *pend;
    unsigned char *fstart;
    unsigned short (*flist)[2];
    int err;
    if ((w = malloc(sizeof *w)) == 0)
        return REG_ESPACE;
    in = w->in;
    post = in;                 /* the postfix stream is built in place */
    ops = w->ops;
    pend = w->pend;
    fstart = w->fstart;
    flist = w->flist;
    /* first pass sizes the program (sets go to a scratch: only the count
     * matters); the second fills the exact-size program's set table */
    if ((err = lex(pattern, cflags & REG_EXTENDED, cflags, in, &nin,
                   0, &nset, &nsub)) != 0)
        goto fail;
    /* Exact-size program: at most two instructions per postfix token plus
     * the trailing SAVE/SAVE/MATCH.  The old fixed struct prog (2 KiB) plus
     * the compiler scratch did not fit grep's ~4 KiB guest heap; sizing the
     * program to the pattern keeps one small allocation per pattern. */
    cap = nin > (MAXPROG - 8) / 2 ? MAXPROG : 2 * nin + 8;
    if ((pg = malloc(sizeof *pg + (size_t)(cap - 1) * sizeof(struct inst)
                     + (size_t)nset * 32)) == 0) {
        err = REG_ESPACE;
        goto fail;
    }
    pg->n = 0;
    pg->nsub = (unsigned char)nsub;
    pg->flags = (unsigned char)cflags;
    pg->nset = (unsigned char)nset;
    pg->entry = 0;
    pg->cap = (unsigned short)cap;
    nset = 0;
    nsub = 0;
    if ((err = lex(pattern, cflags & REG_EXTENDED, cflags, in, &nin,
                   PROG_SETS(pg), &nset, &nsub)) != 0)
        goto fail;
    /* shunting-yard to postfix (in place: post[] is in[]); the input token
     * is copied to scalars first, because a flush can overwrite in[i] */
    for (i = 0; i < nin; ++i) {
        unsigned char t = in[i].t, v = in[i].v;
        if (t == T_LP) {
            if (nops == 64) { err = REG_ESPACE; goto fail; }
            ops[nops].t = t; ops[nops].v = v; nops++;
        } else if (t == T_RP) {
            while (nops && ops[nops - 1].t != T_LP) {
                --nops;
                post[npost].t = ops[nops].t; post[npost].v = ops[nops].v; npost++;
            }
            --nops;
            post[npost].t = T_RP;               /* group close marker */
            post[npost].v = ops[nops].v;
            npost++;
        } else if (t == T_ALT || t == T_CAT) {
            while (nops && ops[nops - 1].t != T_LP && prec(ops[nops - 1].t) >= prec(t)) {
                --nops;
                post[npost].t = ops[nops].t; post[npost].v = ops[nops].v; npost++;
            }
            if (nops == 64) { err = REG_ESPACE; goto fail; }
            ops[nops].t = t; ops[nops].v = v; nops++;
        } else {
            post[npost].t = t; post[npost].v = v; npost++;
        }
    }
    while (nops) {
        --nops;
        post[npost].t = ops[nops].t; post[npost].v = ops[nops].v; npost++;
    }
    cp = pg;
    cpend = pend;
    cnpend = 0;
    cfstart = fstart;
    cflist = flist;
    csp = 0;
    err = REG_ESPACE;
    for (i = 0; i < npost; ++i) {
        unsigned char t = post[i].t, g;
        int pc, close;
        unsigned short s0;
        if (cnpend > MAXPROG * 2 - 8)
            goto fail;
        switch (t) {
        case T_EMPTY:
            if (c_one(I_JMP, 0))
                goto fail;
            break;
        case T_LIT: case T_ANY: case T_SET: case T_BOL: case T_EOL:
            if (c_one(t == T_LIT ? I_CHAR : t == T_ANY ? ((cflags & REG_NEWLINE) ? I_ANYNL : I_ANY)
                      : t == T_SET ? I_SET : t == T_BOL ? I_BOL : I_EOL, post[i].v))
                goto fail;
            break;
        case T_RP:      /* group g: SAVE 2g, fragment, SAVE 2g+1 */
            g = post[i].v;
            if (csp < 1) {
                err = REG_BADPAT;
                goto fail;
            }
            if ((pc = c_new(g ? I_SAVE : I_JMP, (unsigned char)(2 * g), cfstart[csp - 1], 0)) < 0
                || (close = c_new(g ? I_SAVE : I_JMP, (unsigned char)(2 * g + 1), 0, 0)) < 0)
                goto fail;
            c_patch(csp - 1, (unsigned char)close);
            --csp;
            s0 = (unsigned short)cnpend;
            c_dangle((unsigned char)close, 0);
            if (c_push((unsigned char)pc, s0))
                goto fail;
            break;
        case T_CAT:
            if (csp < 2) {
                err = REG_BADPAT;
                goto fail;
            }
            c_patch(csp - 2, cfstart[csp - 1]);
            cflist[csp - 2][0] = cflist[csp - 1][0];
            cflist[csp - 2][1] = cflist[csp - 1][1];
            --csp;
            break;
        case T_ALT:
            if (csp < 2) {
                err = REG_BADPAT;
                goto fail;
            }
            if ((pc = c_new(I_SPLIT, 0, cfstart[csp - 2], cfstart[csp - 1])) < 0)
                goto fail;
            s0 = (unsigned short)cnpend;
            c_append(csp - 2);
            c_append(csp - 1);
            csp -= 2;
            if (c_push((unsigned char)pc, s0))
                goto fail;
            break;
        case T_STAR: case T_PLUS: case T_QUEST:
            if (csp < 1) {
                err = REG_BADRPT;
                goto fail;
            }
            if ((pc = c_new(I_SPLIT, 0, cfstart[csp - 1], 0)) < 0)
                goto fail;
            s0 = (unsigned short)cnpend;
            if (t == T_QUEST) {
                c_append(csp - 1);
                c_dangle((unsigned char)pc, 1);
                --csp;
                if (c_push((unsigned char)pc, s0))
                    goto fail;
            } else {
                unsigned char st0 = cfstart[csp - 1];
                c_patch(csp - 1, (unsigned char)pc);
                c_dangle((unsigned char)pc, 1);
                --csp;
                if (c_push(t == T_STAR ? (unsigned char)pc : st0, s0))
                    goto fail;
            }
            break;
        default:
            err = REG_BADPAT;
            goto fail;
        }
    }
    if (csp > 1) {
        err = REG_BADPAT;
        goto fail;
    }
    {   /* whole pattern inside SAVE 0 / SAVE 1, then MATCH */
        int st = c_new(I_SAVE, 0, csp ? cfstart[0] : 0, 0), e, m;
        if (st < 0 || (e = c_new(I_SAVE, 1, 0, 0)) < 0 || (m = c_new(I_MATCH, 0, 0, 0)) < 0)
            goto fail;
        if (csp)
            c_patch(0, (unsigned char)e);
        else
            pg->in[st].x = (unsigned char)e;
        pg->in[e].x = (unsigned char)m;
        pg->entry = (unsigned char)st;
    }
    free(w);
    re->re_nsub = pg->nsub;
    re->re_impl = pg;
    return 0;
fail:
    free(w);
    free(pg);
    return err ? err : REG_BADPAT;
}

void regfree(regex_t *re)
{
    free(re->re_impl);
    re->re_impl = 0;
}

/* ---- Pike VM ------------------------------------------------------------- */
struct vm {
    struct prog *pg;
    unsigned char ncap;         /* offsets tracked per thread (2 per group) */
    unsigned char *pcs[2];      /* thread program counters */
    regoff_t *caps[2];          /* ncap per thread */
    unsigned char cnt[2];
    unsigned char gen;
    unsigned char *stamp;
};

/* Lazily allocated once on first regexec() (after regcomp() has freed its
 * compiler scratch), then reused across all subsequent regexec() calls:
 * zero per-line malloc/free overhead and 8-bit generation stamps on 6502. */
static unsigned char *vm_pcs0;
static unsigned char *vm_pcs1;
static unsigned char *vm_stamp;
static unsigned char vm_gen = 1;
static unsigned char vm_stk[MAXPROG];

static int vm_ensure_bufs(void)
{
    if (!vm_pcs0) {
        vm_pcs0 = malloc(3 * MAXPROG);
        if (!vm_pcs0)
            return 0;
        vm_pcs1 = vm_pcs0 + MAXPROG;
        vm_stamp = vm_pcs1 + MAXPROG;
        memset(vm_stamp, 0, MAXPROG);
        vm_gen = 1;
    }
    return 1;
}

/* Fast-path addthread when no submatch captures are needed (REG_NOSUB or
 * nmatch == 0): zero malloc, zero memcpy, zero sp*nc multiplication. */
static int addthread_nosub(struct vm *v, int l, unsigned char pc0,
                           const char *s, const char *start, int eflags)
{
    unsigned char sp = 0;
    struct prog *pg = v->pg;
    unsigned char gen = v->gen;
    unsigned char *pcs = v->pcs[l];
    unsigned char cnt = v->cnt[l];
    unsigned char *st = vm_stamp;
    vm_stk[sp++] = pc0;
    while (sp) {
        unsigned char pc = vm_stk[--sp];
        for (;;) {
            struct inst *in;
            if (st[pc] == gen)
                break;
            st[pc] = gen;
            in = &pg->in[pc];
            if (in->op == I_MATCH) {
                v->cnt[l] = cnt;
                return 1;
            }
            if (in->op == I_JMP || in->op == I_SAVE) {
                pc = in->x;
                continue;
            }
            if (in->op == I_SPLIT) {
                vm_stk[sp++] = in->y;
                pc = in->x;
                continue;
            }
            if (in->op == I_BOL) {
                if ((s == start && !(eflags & REG_NOTBOL)) ||
                    ((pg->flags & REG_NEWLINE) && s > start && s[-1] == '\n')) {
                    pc = in->x;
                    continue;
                }
                break;
            }
            if (in->op == I_EOL) {
                if ((!*s && !(eflags & REG_NOTEOL)) ||
                    ((pg->flags & REG_NEWLINE) && *s == '\n')) {
                    pc = in->x;
                    continue;
                }
                break;
            }
            pcs[cnt++] = pc;
            break;
        }
    }
    v->cnt[l] = cnt;
    return 0;
}

/* Check whether pattern is unconditionally anchored at start-of-string (^). */
static int is_bol_anchored(const struct prog *pg)
{
    unsigned char pc, lim = 8;
    if (pg->flags & REG_NEWLINE)
        return 0;
    pc = pg->entry;
    while (lim--) {
        const struct inst *in = &pg->in[pc];
        if (in->op == I_BOL)
            return 1;
        if (in->op == I_SAVE || in->op == I_JMP) {
            pc = in->x;
            continue;
        }
        return 0;
    }
    return 0;
}

/* add thread pc (with caps c) to list l, following SPLIT/JMP/SAVE/BOL/EOL
 * iteratively with an explicit stack */
static void addthread(struct vm *v, int l, unsigned char pc0, const regoff_t *c0, regoff_t pos,
                      const char *s, const char *start, int eflags, regoff_t *work)
{
    static regoff_t cur[20];            /* 6502 / cc65 frames are small */
    regoff_t *cstk = work;      /* MAXPROG x ncap saved capture sets */
    unsigned sp = 0;
    struct prog *pg = v->pg;
    unsigned char nc = v->ncap;
    memcpy(cur, c0, nc * sizeof(regoff_t));
    vm_stk[sp] = pc0;
    memcpy(cstk, cur, nc * sizeof(regoff_t));
    ++sp;
    while (sp) {
        unsigned char pc;
        struct inst *in;
        --sp;
        pc = vm_stk[sp];
        memcpy(cur, cstk + sp * nc, nc * sizeof(regoff_t));
        for (;;) {
            if (v->stamp[pc] == v->gen)
                break;
            v->stamp[pc] = v->gen;
            in = &pg->in[pc];
            if (in->op == I_JMP) {
                pc = in->x;
                continue;
            }
            if (in->op == I_SPLIT) {
                vm_stk[sp] = in->y;
                memcpy(cstk + sp * nc, cur, nc * sizeof(regoff_t));
                ++sp;
                pc = in->x;
                continue;
            }
            if (in->op == I_SAVE) {
                if (in->arg < nc)
                    cur[in->arg] = pos;
                pc = in->x;
                continue;
            }
            if (in->op == I_BOL) {
                if ((s == start && !(eflags & REG_NOTBOL)) || ((pg->flags & REG_NEWLINE) && s > start && s[-1] == '\n')) {
                    pc = in->x;
                    continue;
                }
                break;
            }
            if (in->op == I_EOL) {
                if ((!*s && !(eflags & REG_NOTEOL)) || ((pg->flags & REG_NEWLINE) && *s == '\n')) {
                    pc = in->x;
                    continue;
                }
                break;
            }
            /* consuming instruction or MATCH: a thread */
            v->pcs[l][v->cnt[l]] = pc;
            memcpy(v->caps[l] + v->cnt[l] * nc, cur, nc * sizeof(regoff_t));
            ++v->cnt[l];
            break;
        }
    }
}

int regexec(const regex_t *re, const char *s, size_t nmatch, regmatch_t m[], int eflags)
{
    struct prog *pg = re->re_impl;
    static struct vm v;
    static regoff_t best[20], init[20];
    regoff_t *work;
    int found = 0, l = 0, anchored;
    unsigned i, nprog, nc;
    const char *p = s;
    regoff_t pos = 0, bstart = -1;
    unsigned char startpc;
    if (!pg)
        return REG_BADPAT;
    if (!vm_ensure_bufs())
        return REG_ESPACE;
    if (pg->flags & REG_NOSUB)
        nmatch = 0;
    nprog = pg->n;
    startpc = pg->entry;
    anchored = is_bol_anchored(pg);
    v.pg = pg;
    v.pcs[0] = vm_pcs0;
    v.pcs[1] = vm_pcs1;
    v.stamp = vm_stamp;
    v.cnt[0] = v.cnt[1] = 0;
    v.gen = vm_gen;

    /* Zero-allocation, zero-capture fast path for REG_NOSUB / nmatch == 0 */
    if (nmatch == 0) {
        for (;;) {
            if (!anchored || p == s) {
                if (++v.gen == 0) {
                    memset(vm_stamp, 0, MAXPROG);
                    v.gen = 1;
                }
                for (i = 0; i < v.cnt[l]; ++i)
                    vm_stamp[v.pcs[l][i]] = v.gen;
                if (addthread_nosub(&v, l, startpc, p, s, eflags)) {
                    vm_gen = v.gen;
                    return 0;
                }
            }
            if (!v.cnt[l]) {
                if (anchored) {
                    vm_gen = v.gen;
                    return REG_NOMATCH;
                }
                if (!*p)
                    break;
                ++p;
                continue;
            }
            if (!*p)
                break;
            if (++v.gen == 0) {
                memset(vm_stamp, 0, MAXPROG);
                v.gen = 1;
            }
            v.cnt[!l] = 0;
            {
                unsigned char ch = (unsigned char)*p;
                unsigned char *curpcs = v.pcs[l];
                unsigned char ncur = v.cnt[l];
                for (i = 0; i < ncur; ++i) {
                    struct inst *in = &pg->in[curpcs[i]];
                    int ok = 0;
                    switch (in->op) {
                    case I_CHAR: ok = ch == in->arg; break;
                    case I_ANY: ok = 1; break;
                    case I_ANYNL: ok = ch != '\n'; break;
                    case I_SET: ok = (PROG_SETS(pg)[in->arg * 32 + (ch >> 3)] >> (ch & 7)) & 1; break;
                    }
                    if (ok && addthread_nosub(&v, !l, in->x, p + 1, s, eflags)) {
                        vm_gen = v.gen;
                        return 0;
                    }
                }
            }
            ++p;
            l = !l;
        }
        vm_gen = v.gen;
        return REG_NOMATCH;
    }

    nc = 2 * (unsigned)(nmatch > (size_t)pg->nsub + 1 ? pg->nsub + 1 : nmatch);
    if (nc < 2)
        nc = 2;                 /* always track the overall match */
    v.ncap = (unsigned char)nc;
    v.caps[0] = malloc(2 * nprog * nc * sizeof(regoff_t));
    work = malloc(MAXPROG * nc * sizeof(regoff_t));
    if (!v.caps[0] || !work) {
        free(v.caps[0]);
        free(work);
        return REG_ESPACE;
    }
    v.caps[1] = v.caps[0] + nprog * nc;
    for (i = 0; i < nc; ++i)
        init[i] = -1;
    /* leftmost-longest: a new thread starts at each position only until a
     * match has been found; among matches from the earliest start keep the
     * longest */
    for (;;) {
        if (!found && (!anchored || p == s)) {
            if (++v.gen == 0) {
                memset(vm_stamp, 0, MAXPROG);
                v.gen = 1;
            }
            for (i = 0; i < v.cnt[l]; ++i)
                v.stamp[v.pcs[l][i]] = v.gen;
            addthread(&v, l, startpc, init, pos, p, s, eflags, work);
        }
        if (++v.gen == 0) {
            memset(vm_stamp, 0, MAXPROG);
            v.gen = 1;
        }
        v.cnt[!l] = 0;
        for (i = 0; i < v.cnt[l]; ++i) {
            unsigned char pc = v.pcs[l][i];
            struct inst *in = &pg->in[pc];
            regoff_t *c = v.caps[l] + i * nc;
            int ok = 0;
            unsigned char ch = (unsigned char)*p;
            if (in->op == I_MATCH) {
                if (!found || c[0] < bstart || (c[0] == bstart && pos > best[1])) {
                    memcpy(best, c, nc * sizeof(regoff_t));
                    best[1] = pos;
                    bstart = c[0];
                    found = 1;
                }
                continue;
            }
            if (!ch)
                continue;
            switch (in->op) {
            case I_CHAR: ok = ch == in->arg; break;
            case I_ANY: ok = 1; break;
            case I_ANYNL: ok = ch != '\n'; break;
            case I_SET: ok = (PROG_SETS(pg)[in->arg * 32 + (ch >> 3)] >> (ch & 7)) & 1; break;
            }
            if (ok && (!found || c[0] <= bstart))
                addthread(&v, !l, in->x, c, pos + 1, p + 1, s, eflags, work);
        }
        if (!*p)
            break;
        ++p;
        ++pos;
        l = !l;
        if (!v.cnt[l] && (found || anchored))
            break;
    }
    vm_gen = v.gen;
    free(v.caps[0]);
    free(work);
    if (!found)
        return REG_NOMATCH;
    for (i = 0; i < nmatch; ++i) {
        if (2 * i + 1 < nc) {
            m[i].rm_so = best[2 * i];
            m[i].rm_eo = best[2 * i + 1];
            if (m[i].rm_so < 0 || m[i].rm_eo < 0)
                m[i].rm_so = m[i].rm_eo = -1;
        } else
            m[i].rm_so = m[i].rm_eo = -1;
    }
    return 0;
}

size_t regerror(int err, const regex_t *re, char *buf, size_t size)
{
    static const char *const msg[] = {
        "Success", "No match", "Invalid regular expression", "Invalid collation character",
        "Invalid character class name", "Trailing backslash", "Invalid back reference",
        "Unmatched [ or [^", "Unmatched ( or \\(", "Unmatched \\{", "Invalid content of \\{\\}",
        "Invalid range end", "Memory exhausted", "Invalid preceding regular expression",
    };
    const char *t = err >= 0 && err < (int)(sizeof msg / sizeof msg[0]) ? msg[err] : "Unknown error";
    size_t n = strlen(t) + 1;
    (void)re;
    if (size) {
        size_t k = n < size ? n : size;
        memcpy(buf, t, k - 1);
        buf[k - 1] = 0;
    }
    return n;
}
