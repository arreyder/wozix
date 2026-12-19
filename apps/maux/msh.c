/* msh -- compact POSIX-subset shell for maux (Apple IIe 65C02) and Linux host.
 *
 * 6502-engineered single-bank design ($0800-$BEFF + $D000-$FEFF LC RAM):
 * - Zero stdio, zero realloc/fnmatch/mkstemp/stat/setenv/getcwd/termios/dir bloat.
 * - Single "NAME=VAL" variable store (zero-copy envp for spawn).
 * - Pointer-scanning in-place NUL-sliced execution.
 * - Streaming pipe creation + direct maux_spawn(): up to 9 concurrent stages
 *   within 8 fds/process, even inside scripts (slurped & closed before exec).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#ifdef MSH_HOST
#include <dirent.h>
#include <signal.h>
#include <termios.h>
#include <sys/stat.h>
#else
#include <maux.h>
#include <signal.h>
extern unsigned char maux_mkpath(unsigned char *dst, const char *src);
extern unsigned char maux_path[];
#endif

extern char **environ;

/* A2-1029: zero-page promotion for advisor-selected scalars
 * (a2zp-advisor.py); clang-only and off for MSH_HOST builds. */
#if defined(__clang__) && !defined(MSH_HOST)
#define MSH_ZP __attribute__((section(".zp.bss")))
#else
#define MSH_ZP
#endif

#ifndef MSH_HOST
/* MSH-ALLOC-BEGIN */
/* A2-831: guarded freeing allocator over the linker heap window.
 * A2-829 root cause: the libc allocator's FreeChunk::remove splices
 * its free list through chunk link fields unchecked; one corrupted
 * link (upstream bad free/overrun, unlocalized -- host ASan replay
 * of the Phase 5 scripts is clean, so it is target-only) made the
 * splice write chunk pointers over live code in the child bank
 * (boot2 cycle 223875682). A2-829's never-free bump replacement
 * then OOMed at the first script (A2-830): the parse-before-exec
 * AST must recycle.
 *
 * This allocator keeps recycling (first-fit + split, backward
 * coalesce) but validates before every splice write: each block header
 * carries size + magic; free() only accepts an in-window pointer
 * whose header magic/size validate (anything else leaks silently);
 * malloc only trusts free-list nodes that re-validate, dropping
 * (leaking) bad nodes. A corrupted link can therefore never make
 * the allocator write outside the heap window. Header is 2 bytes:
 * tag in the top two bits, even total block size (>= 4) below. Free blocks
 * chain via the first 2 data bytes. */
extern unsigned char __heap_start[];
extern unsigned char __stack[];
#define MSH_ALLOC_MAGIC 0x4000u /* tag bits in header word (size mask low 14) */
#define MSH_FREE_MAGIC  0x8000u
#define MSH_SZMASK 0x3FFFu
#define MSH_HDR 2u
#define MSH_MINBLOCK 4u
static unsigned char *msh_heap_cur;   /* bump frontier */
static unsigned char *msh_free_head;  /* free-list head */
#define MSH_STACK_GUARD 0x100u /* A2-833: stack is hw page-1 only (crt0
                               * "stack 100"); heap may run to $BE00,
                               * just below the $BE00-$BEFF BC_ZPAGE page */
static unsigned char *msh_heap_hi(void) { return __stack - MSH_STACK_GUARD; }
static unsigned msh_rd16(unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}
static void msh_wr16(unsigned char *blk, unsigned v)
{
    blk[0] = (unsigned char)v;
    blk[1] = (unsigned char)(v >> 8);
}
static int msh_blk_ok(unsigned char *blk, unsigned magic)
{
    unsigned w, sz;
    if (!blk || blk < __heap_start || blk > msh_heap_hi() - MSH_MINBLOCK)
        return 0;
    w = msh_rd16(blk);
    sz = w & MSH_SZMASK;
    if ((w & ~MSH_SZMASK) != magic)
        return 0;
    if (sz < MSH_MINBLOCK || (sz & 1u) || blk + sz > msh_heap_hi())
        return 0;
    return 1;
}
static unsigned char *msh_link_rd(unsigned char *blk)
{
    unsigned v = msh_rd16(blk + MSH_HDR);
    return v == 0xFFFFu ? 0 : __heap_start + v;
}
static void msh_link_wr(unsigned char *blk, unsigned char *tgt)
{
    msh_wr16(blk + MSH_HDR, tgt ? (unsigned)(tgt - __heap_start) : 0xFFFFu);
}
void *malloc(size_t n)
{
    unsigned want = (unsigned)((n + MSH_HDR + 1) & ~(size_t)1);
    unsigned char *hi = msh_heap_hi();
    unsigned char *prev = 0, *blk = msh_free_head;
    if (want < MSH_MINBLOCK) want = MSH_MINBLOCK;
    while (blk) {
        unsigned char *nx;
        unsigned sz;
        if (!msh_blk_ok(blk, MSH_FREE_MAGIC))
            break; /* bad node: abandon list tail, use bump frontier */
        nx = msh_link_rd(blk); /* untrusted until validated next round */
        sz = msh_rd16(blk) & MSH_SZMASK;
        if (sz >= want) {
            unsigned char *rem;
            if (prev) msh_link_wr(prev, nx);
            else msh_free_head = nx;
            if (sz >= want + 64) { /* split tail back via free */
                rem = blk + want;
                msh_wr16(blk, want | MSH_ALLOC_MAGIC); /* owns [blk,rem) */
                msh_wr16(rem, (sz - want) | MSH_ALLOC_MAGIC);
                free(rem + MSH_HDR);
            } else {
                msh_wr16(blk, sz | MSH_ALLOC_MAGIC);
            }
            return blk + MSH_HDR;
        }
        prev = blk;
        blk = nx;
    }
    {
        unsigned char *p = msh_heap_cur ? msh_heap_cur : __heap_start;
        if (p + want > hi) return 0;
        msh_heap_cur = p + want;
        msh_wr16(p, want | MSH_ALLOC_MAGIC);
        return p + MSH_HDR;
    }
}
void free(void *ptr)
{
    unsigned char *blk;
    unsigned sz;
    if (!ptr) return;
    blk = (unsigned char *)ptr - MSH_HDR;
    if (!msh_blk_ok(blk, MSH_ALLOC_MAGIC)) return; /* leak bad frees */
    sz = msh_rd16(blk) & MSH_SZMASK;
    /* Walk only as far as blk. A complete predecessor must end at
     * or before this already validated header. Read and check each
     * header once, retaining the tag for the coalescing decision. */
    if (msh_free_head) {
        unsigned char *cur = __heap_start;
        while (cur < blk) {
            unsigned w = msh_rd16(cur);
            unsigned s = w & MSH_SZMASK;
            unsigned tag = w & ~MSH_SZMASK;
            if ((tag != MSH_ALLOC_MAGIC && tag != MSH_FREE_MAGIC) ||
                s < MSH_MINBLOCK || (s & 1u) || s > (unsigned)(blk - cur))
                break;
            if (cur + s == blk && tag == MSH_FREE_MAGIC) {
                msh_wr16(cur, (s + sz) | MSH_FREE_MAGIC);
                return;
            }
            cur += s;
        }
    }
    msh_wr16(blk, sz | MSH_FREE_MAGIC);
    msh_link_wr(blk, msh_free_head);
    msh_free_head = blk;
}
void *realloc(void *ptr, size_t n)
{
    void *q = malloc(n);
    unsigned char *blk;
    size_t oldn;
    if (!q) return 0;
    if (!ptr) return q;
    blk = (unsigned char *)ptr - MSH_HDR;
    oldn = msh_blk_ok(blk, MSH_ALLOC_MAGIC) ? (size_t)((msh_rd16(blk) & MSH_SZMASK) - MSH_HDR) : 0;
    if (oldn) memcpy(q, ptr, oldn < n ? oldn : n);
    free(ptr);
    return q;
}
void *calloc(size_t a, size_t b)
{
    size_t n = a * b;
    void *p = malloc(n);
    if (p) memset(p, 0, n);
    return p;
}
/* MSH-ALLOC-END */
#endif

#ifdef __clang__
#define NOINLINE __attribute__((noinline))
#ifdef MSH_USE_LC
#define LC_CODE  __attribute__((noinline, section(".lc.text")))
#else
#define LC_CODE  NOINLINE
#endif
#else
#define NOINLINE
#define LC_CODE
#endif

typedef unsigned char u8;
typedef signed char   i8;
typedef unsigned int  u16;

#define QM 0x01
#define QE 0x02

#define MAX_PIPE  9
#define MAX_ARGS  24 /* A2-833: SCmd peak trim (was 40) */
#define MAX_ASSIGN 4
#define MAX_REDIR 4
#define MAX_JOBS  16
#define MAX_HIST  8
#define MAX_LINE  255

typedef struct { char *d; u16 n, c; } SB;

static NOINLINE void *xmalloc(u16 n)
{
    void *p = malloc(n ? n : 1);
    if (!p) { if (write(2, "msh: oom\n", 9)) {} _exit(1); }
    return p;
}
static NOINLINE char *xstrndup(const char *s, u16 n)
{
    char *r = xmalloc((u16)(n + 1));
    if (n) memcpy(r, s, n);
    r[n] = 0; return r;
}
static NOINLINE char *xstrdup(const char *s) { return xstrndup(s, (u16)strlen(s)); }
static NOINLINE u8 streq(const char *a, const char *b) { return (u8)(strcmp(a, b) == 0); }

static NOINLINE void sb_init(SB *b) { b->d = 0; b->n = b->c = 0; }
/* A2-821: sb_n can be entered frameless (sibling jmp) on the
 * failed-open exit path; its epilogue then pops stack residue.
 * sb_n is now a NOINLINE trampoline planting a real jsr frame
 * over sb_n_impl (eval_str_top A2-809 pattern). */
static NOINLINE void sb_n_impl(SB *b, const char *s, u16 n);
static NOINLINE void sb_n(SB *b, const char *s, u16 n)
{
    sb_n_impl(b, s, n);
    __asm__ volatile("" ::: "memory");
}
static NOINLINE void sb_n_impl(SB *b, const char *s, u16 n)
{
    if (!n) return;
    if (b->n + n + 1 > b->c) {
        u16 nc = (u16)(b->n + n + 33);
        char *nd = xmalloc(nc);
        if (b->d) { memcpy(nd, b->d, b->n); free(b->d); }
        b->d = nd; b->c = nc;
    }
    memcpy(b->d + b->n, s, n);
    b->n = (u16)(b->n + n); b->d[b->n] = 0;
}
static NOINLINE void sb_c(SB *b, char ch) { sb_n(b, &ch, 1); }
static NOINLINE void sb_s(SB *b, const char *s) { sb_n(b, s, (u16)strlen(s)); }
static char *sb_take(SB *b) { return b->d ? b->d : xstrdup(""); }

static NOINLINE void outn(int fd, const char *s, u16 n)
{
    while (n) { int w = write(fd, s, n); if (w <= 0) break; s += w; n = (u16)(n - (u16)w); }
}
static void outs(int fd, const char *s) { outn(fd, s, (u16)strlen(s)); }
static NOINLINE void err2(const char *a, const char *b) { outs(2, "msh: "); outs(2, a); outs(2, b); outn(2, "\n", 1); }

static NOINLINE u8 is_id(char c)
{
    return (u8)((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_');
}
static u8 is_ws(char c) { return (u8)(c == ' ' || c == '\t'); }
static NOINLINE u8 is_sep(char c) { return (u8)(!c || strchr(" \t\n;&|()", c) != 0); }

static NOINLINE int parse_int(const char *s)
{
    int v = 0; u8 neg = 0;
    while (is_ws(*s)) ++s;
    if (*s == '-') { neg = 1; ++s; } else if (*s == '+') ++s;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}
/* A2-915: the one 16-bit divide. llvm-mos links five libgcc routines for `/`
 * and `%` on 16 bits (__udivmodhi4, __udivhi3, __umodhi3, __divhi3, __modhi3:
 * 802 bytes of the 46 KB); the arithmetic of $(( )) is all that needs them (the
 * decimal output subtracts powers of ten). Shift and subtract: n / d, and the
 * remainder in *r (d != 0). unsigned short, not u16: 16 bits on the host too. */
typedef unsigned short u16s;
static LC_CODE u16s udm(u16s n, u16s d, u16s *r)
{
    u16s q = 0, m = 0; u8 i;
    for (i = 16; i; --i) {
        m = (u16s)(m << 1 | n >> 15); n = (u16s)(n << 1); q = (u16s)(q << 1);
        if (m >= d) { m = (u16s)(m - d); ++q; }
    }
    *r = m; return q;
}
/* C's signed / and %: toward zero, the remainder has the dividend's sign */
static LC_CODE int sdm(int l, int r, u8 rem)
{
    u16s m, q = udm(l < 0 ? (u16s)-l : (u16s)l, r < 0 ? (u16s)-r : (u16s)r, &m);
    if (rem) return l < 0 ? -(int)m : (int)m;
    return (l < 0) != (r < 0) ? -(int)q : (int)q;
}
static NOINLINE void int_str(int v, char *buf)
{
    static const u16 pw[5] = { 10000, 1000, 100, 10, 1 };
    u8 p = 0, i, d, any = 0; u16 u;
    if (v < 0) { buf[p++] = '-'; u = (u16)(-(v + 1)) + 1; } else u = (u16)v;
    for (i = 0; i < 5; ++i) {           /* subtract the powers of ten: no divide */
        for (d = 0; u >= pw[i]; ++d) u -= pw[i];
        if (d || any || i == 4) { buf[p++] = (char)('0' + d); any = 1; }
    }
    buf[p] = 0;
}

static NOINLINE u8 pmatch(const char *p, const char *s)
{
    while (*p) {
        if (*p == '*') {
            while (*p == '*') ++p;
            if (!*p) return 1;
            do { if (pmatch(p, s)) return 1; } while (*s++);
            return 0;
        }
        if (!*s) return 0;
        if (*p == '?') { ++p; ++s; continue; }
        if (*p == '[') {
            u8 neg = 0, ok = 0; const char *q = p + 1;
            if (*q == '!' || *q == '^') { neg = 1; ++q; }
            while (*q && *q != ']') {
                if (q[1] == '-' && q[2] && q[2] != ']') {
                    if ((u8)*s >= (u8)q[0] && (u8)*s <= (u8)q[2]) ok = 1;
                    q += 3;
                } else { if (*s == *q) ok = 1; ++q; }
            }
            if (!*q) { if (*s != '[') return 0; ++p; ++s; continue; }
            if (ok == neg) return 0;
            p = q + 1; ++s; continue;
        }
        if (*p == '\\' && p[1]) ++p;
        if (*p != *s) return 0;
        ++p; ++s;
    }
    return (u8)(*s == 0);
}

/* ---- Raw directory walker ---- */
static NOINLINE void dir_walk(const char *dir, void (*cb)(const char *name))
{
#ifdef MSH_HOST
    DIR *dp = opendir(dir); struct dirent *de;
    if (!dp) return;
    while ((de = readdir(dp)) != 0) cb(de->d_name);
    closedir(dp);
#else
    int fd = open(dir, O_RDONLY);
    u8 *blk, entlen, epb, slot; u16 fcnt, seen = 0;
    if (fd < 0) return;
    blk = xmalloc(512);
    if (read(fd, blk, 512) != 512 || (blk[4] & 0xF0) < 0xE0) { free(blk); close(fd); return; }
    entlen = blk[0x23]; epb = blk[0x24]; fcnt = (u16)(blk[0x25] | ((u16)blk[0x26] << 8)); slot = 1;
    while (seen < fcnt) {
        /* A2-1920: a direct-boot Minix directory holding a name over 15
         * characters is synthesized with 56-byte entries; e[39] is the full
         * length and e[40..54] the characters after the standard 15.  The
         * merged loop keeps the added code small (msh is within 100 B of the
         * $BE00 ceiling at RC4; see the A2-1920 report). */
        static char dnm[31]; u8 *e, n, i; u16 cm; const u8 *p;
        if (slot >= epb) { if (read(fd, blk, 512) != 512) break; slot = 0; }
        e = blk + 4 + (u16)slot * entlen; ++slot;
        if (!(e[0] & 0xF0)) continue;
        ++seen; n = (u8)(e[0] & 0x0F);
        p = e + 1;
        if (entlen >= 40 && e[39] > 15) n = e[39] > 30 ? 30 : e[39];
        /* GS/OS case word (bytes $1C/$1D): bit 15 = valid, then one bit per
         * character, set = lower case. Without it a name is ProDOS upper case
         * and is folded; a Minix directory sets it with no bits (verbatim). */
        cm = (u16)(e[0x1C] | ((u16)e[0x1D] << 8));
        if (!(cm & 0x8000)) cm = 0xFFFF;
        for (i = 0; i < n; ++i) { char c; if (i == 15) p = e + 40; c = (char)(*p++ & 0x7F); cm <<= 1; dnm[i] = ((cm & 0x8000) && c >= 'A' && c <= 'Z') ? (char)(c | 0x20) : c; }
        dnm[n] = 0; cb(dnm);
    }
    free(blk); close(fd);
#endif
}

/* ---- Shell state ---- */
typedef struct Var { char *kv; u8 exp; struct Var *next; } Var;
typedef struct Fn  { char *name, *body; struct Fn *next; } Fn;

static Var *vars;
static Fn  *funcs;
static pid_t jpids[MAX_JOBS];
static char *hist[MAX_HIST];
static MSH_ZP u8 hcnt;          /* A2-1073: 9 abs refs */

static char *arg0 = "msh";
static MSH_ZP char **pos_av;    /* A2-1073: 18 refs, address never taken */
static MSH_ZP int pos_ac;       /* A2-1029: 20 refs, address never taken */
static MSH_ZP int last_rc;      /* A2-1073: 14 refs, address never taken */
static int exit_code, ret_code;
/* A2-780: last command-substitution status + ran flag. An
 * assignment-only statement takes the LAST substitution's status
 * (POSIX), so exec_simple's ac==0 path adopts subst_rc when
 * subst_dirty; without it last_rc=rc (0) clobbered $? after
 * out=$(...) even when the child exited nonzero. */
static int subst_rc;
static u8 subst_dirty;
static pid_t last_bg;
static u8 opt_e, opt_i;
static MSH_ZP u8 is_tty;        /* A2-1073: 8 refs, address never taken */
static MSH_ZP u8 in_cond;       /* A2-1029: 13 refs, address never taken */
static MSH_ZP u8 exiting, returning;   /* A2-1029: 9/11 refs, never taken */
static MSH_ZP u8 brk_n, cont_n; /* A2-1073: 7/7 refs, address never taken */
static u8 loop_dep, func_dep, hd_seq;
static char cmd_path[65];
/* A2-1078: one-entry PATH lookup cache (bash-hash semantics).  The cache
 * is keyed on path_gen, which bumps on every PATH assignment/unset, so a
 * PATH change invalidates it stat-safely.  A hit skips the vget scan, the
 * per-directory mkpath+GFI probes, and the string rebuilds.  Only positive
 * hits are cached (a command created later in a PATH dir must be found).
 * Like bash hashing, a hit does not re-stat: if the file vanished, spawn
 * fails with 126 instead of falling through to the next PATH entry. */
static u16 path_gen;
static char fc_name[16];
static char fc_path[65];
static u16 fc_gen;
static u8 fc_valid;
static char id_buf[32];
static char line_buf[MAX_LINE + 2];
static char fbuf[256];
static char *env_tab[64];

static NOINLINE const char *copy_id(const char *s, const char *lim)
{
    u8 n = 0;
    while (s < lim && is_id(*s) && n < 31) id_buf[n++] = *s++;
    id_buf[n] = 0; return s;
}
static u8 valid_name(const char *s, const char *e)
{
    if (s >= e || (*s >= '0' && *s <= '9') || !is_id(*s)) return 0;
    while (++s < e) if (!is_id(*s)) return 0;
    return 1;
}
static NOINLINE Var *vfind_n(const char *nm, u16 nl)
{
    Var *v = vars;
    while (v) { if (!strncmp(v->kv, nm, nl) && v->kv[nl] == '=') return v; v = v->next; }
    return 0;
}
static NOINLINE const char *vget(const char *nm)
{
    u16 nl = (u16)strlen(nm); Var *v = vfind_n(nm, nl);
    return v ? v->kv + nl + 1 : 0;
}
static NOINLINE void path_touch(const char *nm, u16 nl)
{
    if (nl == 4 && !strncmp(nm, "PATH", 4)) ++path_gen;
}
static NOINLINE void vset_kv(const char *kv, u16 nl, i8 exp)
{
    Var *v;
    path_touch(kv, nl);
    v = vfind_n(kv, nl);
    if (v) { free(v->kv); v->kv = xstrdup(kv); if (exp) v->exp = (u8)(exp > 0); }
    else { v = xmalloc(sizeof(Var)); v->kv = xstrdup(kv); v->exp = (u8)(exp > 0); v->next = vars; vars = v; }
}
static NOINLINE void vset(const char *nm, const char *val, i8 exp)
{
    u16 nl = (u16)strlen(nm), vl;
    if (!val) { Var *v = vfind_n(nm, nl); if (v) { if (exp) v->exp = (u8)(exp > 0); return; } val = ""; }
    vl = (u16)strlen(val);
    {
        char *kv = xmalloc((u16)(nl + vl + 2));
        memcpy(kv, nm, nl); kv[nl] = '='; memcpy(kv + nl + 1, val, vl + 1);
        vset_kv(kv, nl, exp); free(kv);
    }
}
static NOINLINE void vunset(const char *nm)
{
    u16 nl = (u16)strlen(nm); Var **pp = &vars;
    while (*pp) {
        if (!strncmp((*pp)->kv, nm, nl) && (*pp)->kv[nl] == '=') { Var *v = *pp; *pp = v->next; free(v->kv); free(v); path_touch(nm, nl); return; }
        pp = &(*pp)->next;
    }
}
static NOINLINE u8 build_envp(void)
{
    u8 i = 0; Var *v;
    for (v = vars; v && i < 55; v = v->next) if (v->exp) env_tab[i++] = v->kv;
    env_tab[i] = 0; return i;
}
static NOINLINE void free_elems(char **v, int n) { while (n > 0) free(v[--n]); }

static NOINLINE Fn *ffind(const char *nm)
{
    Fn *f = funcs;
    while (f) { if (streq(f->name, nm)) return f; f = f->next; }
    return 0;
}
static NOINLINE void fset(const char *nm, const char *body)
{
    Fn *f = ffind(nm);
    if (f) { free(f->body); f->body = xstrdup(body); return; }
    f = xmalloc(sizeof(Fn)); f->name = xstrdup(nm); f->body = xstrdup(body);
    f->next = funcs; funcs = f;
}

static NOINLINE i8 file_kind(const char *path, u8 *nonempty)
{
#ifdef MSH_HOST
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (nonempty) *nonempty = (u8)(st.st_size > 0);
    return S_ISDIR(st.st_mode) ? 2 : 1;
#else
    u8 gfi[18];
    if (maux_mkpath(maux_path, path) != 0) return 0;
    gfi[0] = 10; gfi[1] = (u8)(u16)maux_path; gfi[2] = (u8)((u16)maux_path >> 8);
    if (maux_syscall(0xC4, gfi) != 0) return 0;
    if (gfi[4] == 0x0F || gfi[7] == 0x0D || gfi[7] == 0x0F) { if (nonempty) *nonempty = 1; return 2; }
    if (nonempty) {
        int fd = open(path, O_RDONLY); *nonempty = 0;
        if (fd >= 0) { if (read(fd, fbuf, 1) > 0) *nonempty = 1; close(fd); }
    }
    return 1;
#endif
}

static NOINLINE u8 find_cmd(const char *cmd, char *out)
{
    const char *p;
    if (!cmd || !*cmd) return 0;
    /* A2-1938: `out` is cmd_path[65] and neither copy below was bounded, so
     * a path-form token >64 chars or a PATH-scan token longer than the
     * 64-k room left overflowed it (ASAN global-buffer-overflow on HOST;
     * adjacent BSS corruption on the //e).  Reject instead of copying: a
     * >64-char path cannot exist (maux_path is shorter), and a no-slash
     * command name is a single directory entry, whose length field is the
     * low 4 bits (dir_walk: `n = e[0] & 0x0F`), so >15 chars can never
     * name a real file.  With n <= 15 the PATH scan needs no further check:
     * k is capped at 48 (+1 for '/') and 49+15+1 == sizeof(cmd_path).
     * Over-length tokens are rejected as "not found" (a distinct
     * ENAMETOOLONG message would cost ~25 B msh.bin does not have). */
    if (strchr(cmd, '/')) {
        if (strlen(cmd) > (u16)(sizeof(cmd_path) - 1)) return 0;
        strcpy(out, cmd); return (u8)(file_kind(out, 0) == 1);
    }
    if (strlen(cmd) > (u16)(sizeof(fc_name) - 1)) return 0;
    if (fc_valid && fc_gen == path_gen && streq(fc_name, cmd)) { strcpy(out, fc_path); return 1; }
    p = vget("PATH"); if (!p || !*p) p = "/bin";
    while (*p) {
        u8 k = 0;
        while (*p && *p != ':' && k < 48) out[k++] = *p++;
        if (k && out[k - 1] != '/') out[k++] = '/';
        strcpy(out + k, cmd);
        if (file_kind(out, 0) == 1) {
            strcpy(fc_name, cmd); strcpy(fc_path, out);   /* n <= 15 here */
            fc_gen = path_gen; fc_valid = 1;
            return 1;
        }
        if (*p == ':') ++p;
    }
    return 0;
}

static NOINLINE char *slurp_fd(int fd)
{
    SB b; int n; sb_init(&b);
    /* A2-1944 (F10): read 255 B at a time.  Each sb_n regrow allocates
     * old+chunk+33 before freeing old, and the guarded heap only coalesces
     * backward, so 128 B steps crept the ~9.6 KiB heap's frontier until a
     * ~2.2 KiB script OOMed (scripts/check-a21944-slurp-heap.py). */
    while ((n = read(fd, fbuf, 255)) > 0) {
#ifndef MSH_HOST
        if (fd >= 3) {
            u8 i;
            for (i = 0; i < (u8)n; ++i) {
                char c = (char)(fbuf[i] & 0x7F);
                fbuf[i] = (c == '\r') ? '\n' : c;
            }
        }
#endif
        sb_n(&b, fbuf, (u16)n);
    }
    return sb_take(&b);
}

static int eval_str(char *s);
static int eval_str_top(char *s);
static char *expand_nosplit(const char *w, u8 hd);

#ifdef MSH_USE_LC
extern char __maux_lc_lma[], __maux_lc_vma[], __maux_lc_size[];
extern const u8 __maux_lc_sig_ref[8];
static const char *self_path = "/bin/msh";
static NOINLINE void maux_lc_reload(void)
{
    /* A2-837/A2-1530/A2-1606: reload from the running binary named by
     * argv[0] (self_path).  If that will not open, resolve the REAL shell
     * (/bin/msh.real) before PATH's "msh": since A2-1494 /bin/msh is the
     * mshwrap console wrapper, whose LC bytes are not this build -- loading
     * it fails the signature check and every fork child _exit(126)s (empty
     * $( ), dead subshells and & jobs).  cmd_path is free here: nothing
     * live in it survives a fork.  The sig check below pins the build. */
    const char *sp = self_path;
    int fd = open(sp, O_RDONLY);
    if (fd < 0 && (find_cmd("msh.real", cmd_path) || find_cmd("msh", cmd_path)))
        fd = open(cmd_path, O_RDONLY);
    u16 rem = (u16)__maux_lc_size, off = 0;
    u8 *dst = (u8 *)__maux_lc_vma, i;
    volatile u8 *lc = (volatile u8 *)0xC08B;
    /* A2-885: seek past the BIN prefix where the kernel can (direct boot,
     * ProDOS). A post-cutover VFS fd cannot (A2-839: PRC_SETMARK rejects
     * OFT_VFS), so read and discard the prefix there. */
    u16 skip = (u16)__maux_lc_lma - 0x0800;
    if (fd < 0) _exit(126);
    /* SET_MARK, its parameter block built in fbuf (smaller than a helper) */
    fbuf[0] = 2; fbuf[1] = (char)fd; *(u16 *)(fbuf + 2) = skip; fbuf[4] = 0;
    if (maux_syscall(0xCE, fbuf) == 0) skip = 0;
    while (skip) {
        int n = read(fd, fbuf, skip > 128 ? 128 : skip);
        if (n <= 0) _exit(126);
        skip = (u16)(skip - (u16)n);
    }
    while (rem) {
        int n = read(fd, fbuf, rem > 128 ? 128 : rem);
        if (n <= 0) break;
        /* Re-latch LC bank write-enable after read() syscall/ProDOS MLI */
        (void)*lc; (void)*lc;
        memcpy(dst + off, fbuf, (u16)n);
        off = (u16)(off + (u16)n); rem = (u16)(rem - (u16)n);
    }
    close(fd);
    if (rem) _exit(126);
    /* Verify the reloaded $D000 overlay matches this exact running build (L3). */
    (void)*lc; (void)*lc;
    for (i = 0; i < 8; ++i)
        if (dst[i] != __maux_lc_sig_ref[i]) _exit(126);
}
static NOINLINE pid_t msh_fork(void)
{
    pid_t p = fork();
    if (p == 0) maux_lc_reload();
    return p;
}
#else
#define msh_fork() fork()
#endif

/* ---- Arithmetic $(( ... )) (LC) ---- */
static MSH_ZP const char *ap;   /* A2-1029: 26 refs, address never taken */
static int a_prec(u8 minp);
static int a_prec_top(u8 minp);
static LC_CODE int a_atom(void)
{
    int v; while (*ap == ' ' || *ap == '\t' || *ap == '\n') ++ap;
    if (*ap == '(') { ++ap; v = a_prec(1); while (*ap == ' ' || *ap == '\t') ++ap; if (*ap == ')') ++ap; return v; }
    if (*ap == '+' || *ap == '-' || *ap == '!') {
        char op = *ap++; v = a_atom();
        return op == '-' ? -v : op == '!' ? !v : v;
    }
    if (*ap >= '0' && *ap <= '9') { v = 0; while (*ap >= '0' && *ap <= '9') v = v * 10 + (*ap++ - '0'); return v; }
    if (is_id(*ap)) { const char *s; ap = copy_id(ap, ap + 31); s = vget(id_buf); return s ? parse_int(s) : 0; }
    return 0;
}
static LC_CODE int a_prec(u8 minp)
{
    static const char ops[] = "==\1!=\2<=\3>=\4<\0\5>\0\6+\0\7-\0\10*\0\11/\0\12%\0\13";
    static const u8 prs[] = { 0, 1, 1, 2, 2, 2, 2, 3, 3, 4, 4, 4 };
    int l = a_atom();
    for (;;) {
        const char *q; u8 op = 0, adv = 1; int r;
        while (*ap == ' ' || *ap == '\t' || *ap == '\n') ++ap;
        for (q = ops; *q; q += 3)
            if (ap[0] == q[0] && (!q[1] || ap[1] == q[1])) { op = (u8)q[2]; adv = (u8)(q[1] ? 2 : 1); break; }
        if (!op || prs[op] < minp) break;
        ap += adv; r = a_prec((u8)(prs[op] + 1));
        if (op == 1) l = (l == r); else if (op == 2) l = (l != r);
        else if (op == 3) l = (l <= r); else if (op == 4) l = (l >= r);
        else if (op == 5) l = (l < r);  else if (op == 6) l = (l > r);
        else if (op == 7) l += r;       else if (op == 8) l -= r;
        else if (op == 9) l *= r;
        else l = r ? sdm(l, r, op == 11) : 0;
    }
    return l;
}

/* A2-811: LC outermost-entry trampoline for a_prec. The
 * A2-810 post child wild-returned from a_prec's epilogue
 * walker ($F6F5 plyx4+rts -> $C201 ROM slide): the LC
 * far-call return stub tail-jmps into a_prec's body at
 * $F63E (identical-tail merge with exp_dollar's post-call
 * tail), so a_prec's epilogue rts consumed the stub's
 * inherited entry frame instead of a jsr-planted one --
 * the A2-809 stale-frame class through the LC path. The
 * volatile sink forbids a sibling jmp in the trampoline,
 * and exp_dollar's tail now ends in a real jsr to it, so
 * no merged tail can enter a_prec's body frameless.
 * Nested entries (a_atom parens, a_prec recursion) call
 * a_prec directly and plant frames normally. */
static LC_CODE int a_prec_top(u8 minp)
{
    volatile int r = a_prec(minp);
    return r;
}

/* ---- Command substitution ---- */
static NOINLINE int wait_one(pid_t pid);
static NOINLINE void fg_job(pid_t pid);
static NOINLINE char *run_cmdsubst(const char *cmd, u16 len)
{
    int pfd[2]; pid_t pid; char *res; u16 n;
    if (pipe(pfd) < 0) { subst_rc = 1; subst_dirty = 1; last_rc = 1; return xstrdup(""); }
    pid = msh_fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); subst_rc = 1; subst_dirty = 1; last_rc = 1; return xstrdup(""); }
    if (pid == 0) {
        char *cp = xstrndup(cmd, len);
        int rc;
        close(pfd[0]); dup2(pfd[1], 1); close(pfd[1]);
        /* A2-1544/A2-1606: keep is_tty so the substitution's own child is
         * declared as the PTY foreground job; ^C kills that job and the
         * pipe EOFs.  A ^C that set `returning` or returned 128 propagates
         * as this child's own signal death (0x82) so the parent's wait_one
         * drops the rest of the line. */
        rc = eval_str_top(cp);
        if (returning)
            rc = 128;
        if (rc == 128)
            kill(getpid(), SIGINT);
        _exit(rc);
    }
    fg_job(pid);                        /* ^C while we read its output */
    close(pfd[1]); res = slurp_fd(pfd[0]); close(pfd[0]);
    subst_rc = wait_one(pid);
    if (subst_rc == 128)
        returning = 1;              /* A2-1606: ^C inside $( ): drop the line */
    subst_dirty = 1;
    last_rc = subst_rc;
    n = (u16)strlen(res); while (n > 0 && res[n - 1] == '\n') res[--n] = 0;
    return res;
}

/* ---- Atom scanner & expansion ---- */
static NOINLINE const char *skip_atom(const char *p)
{
    if (*p == '\\' && p[1]) return p + 2;
    if (*p == '\'') { ++p; while (*p && *p != '\'') ++p; return *p ? p + 1 : p; }
    if (*p == '"') {
        ++p;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p += 2;
            else if (*p == '$' && p[1] == '(') p = skip_atom(p);
            else ++p;
        }
        return *p ? p + 1 : p;
    }
    if (*p == '$' && (p[1] == '(' || p[1] == '{')) {
        char op = p[1], cl = (char)(op == '(' ? ')' : '}'); u8 d = 1; p += 2;
        while (*p && d) {
            if (*p == '\'' || *p == '"' || *p == '\\') { p = skip_atom(p); continue; }
            if (*p == op) ++d; else if (*p == cl) --d;
            ++p;
        }
        return p;
    }
    return *p ? p + 1 : p;
}

static NOINLINE void sb_q(SB *b, const char *s, u8 q)
{
    if (!q) { sb_s(b, s); return; }
    while (*s) { sb_c(b, QM); sb_c(b, *s++); }
}

static NOINLINE const char *get_spec(char c, char *nb, char **al)
{
    int i; SB b; *al = 0;
    if (c == '?') { int_str(last_rc, nb); return nb; }
    if (c == '$') { int_str((int)getpid(), nb); return nb; }
    if (c == '!') { if (!last_bg) return ""; int_str((int)last_bg, nb); return nb; }
    if (c == '#') { int_str(pos_ac, nb); return nb; }
    if (c == '0') return arg0;
    if (c >= '1' && c <= '9') { i = c - '1'; return (i < pos_ac) ? pos_av[i] : ""; }
    if (c == '*' || c == '@') {
        sb_init(&b);
        for (i = 0; i < pos_ac; ++i) { if (i) sb_c(&b, ' '); sb_s(&b, pos_av[i]); }
        *al = sb_take(&b); return *al;
    }
    return 0;
}

static LC_CODE const char *exp_dollar(SB *b, const char *s, u8 dq, u8 mark)
{
    char nb[12], *al = 0; const char *v; u8 q = (u8)(dq && mark);
    if (s[1] == '(' && s[2] == '(') {
        const char *p = s + 3; u8 d = 2; char *sub, *ex;
        while (*p && d) { if (*p == '(') ++d; else if (*p == ')') { --d; if (!d) break; } ++p; }
        sub = xstrndup(s + 3, (u16)(p > s + 3 ? (u16)(p - s - 4) : 0));
        ex = expand_nosplit(sub, 1); free(sub);
        /* A2-811: keep this tail unmerged. Without a barrier
         * the compiler tail-merges exp_dollar's continuation
         * into a_prec's loop head ($F64E), and the LC far-call
         * return stub then jmps into a_prec's body with no
         * jsr-planted frame. The empty volatile asm blocks
         * identical-tail merging across the two functions. */
        __asm__ volatile("" ::: "memory");
        ap = ex; int_str(a_prec_top(1), nb); free(ex);
        sb_q(b, nb, q); return *p ? p + 1 : p;
    }
    if (s[1] == '(') {
        const char *end = skip_atom(s);
        char *res = run_cmdsubst(s + 2, (u16)(end > s + 3 ? (u16)(end - s - 3) : 0));
        sb_q(b, res, q); free(res); return end;
    }
    if (s[1] == '{') {
        const char *end = skip_atom(s), *lim = (end > s && end[-1] == '}') ? end - 1 : end, *p = s + 2;
        u8 getlen = 0, colon = 0; char op = 0, *nm = 0; const char *out = 0; char *own = 0;
        if (p < lim && *p == '#' && p + 1 < lim) { getlen = 1; ++p; }
        if (p < lim && !is_id(*p)) { id_buf[0] = *p++; id_buf[1] = 0; }
        else p = copy_id(p, lim);
        v = !id_buf[1] ? get_spec(id_buf[0], nb, &al) : 0;
        if (!v) v = vget(id_buf);
        if (getlen) { int_str(v ? (int)strlen(v) : 0, nb); out = nb; }
        else if (p < lim) {
            u8 empty; char *w;
            if (*p == ':') { colon = 1; ++p; }
            if (p < lim) op = *p++;
            empty = (u8)(!v || (colon && !*v));
            w = xstrndup(p, (u16)(lim - p));
            if (op == '=' && empty) nm = xstrdup(id_buf);
            if (op == '+' ? !empty : empty) own = expand_nosplit(w, 0);
            free(w);
            if (op == '+') out = empty ? 0 : own;
            else { if (nm) { vset(nm, own, 0); free(nm); } out = empty ? own : v; }
        } else out = v;
        if (out) sb_q(b, out, q);
        free(own); free(al); return end;
    }
    if ((v = get_spec(s[1], nb, &al)) != 0) { sb_q(b, v, q); free(al); return s + 2; }
    if (is_id(s[1]) && !(s[1] >= '0' && s[1] <= '9')) {
        const char *p = copy_id(s + 1, s + 32);
        v = vget(id_buf); if (v) sb_q(b, v, q);
        return p;
    }
    if (q) sb_c(b, QM);
    sb_c(b, '$'); return s + 1;
}

static NOINLINE void expand_into(SB *b, const char *p, u8 hd)
{
    u8 sq = 0, dq = 0, mark = (u8)!hd;
    while (*p) {
        char c = *p;
        if (!hd && !dq && c == '\'') { sq = (u8)!sq; ++p; if (!sq && !b->n) sb_c(b, QE); continue; }
        if (sq) { if (mark) sb_c(b, QM); sb_c(b, c); ++p; continue; }
        if (!hd && c == '"') { dq = (u8)!dq; ++p; if (!dq && !b->n) sb_c(b, QE); continue; }
        if (c == '\\' && p[1]) {
            char nx = p[1];
            if ((!dq && !hd) || nx == '$' || nx == '"' || nx == '\\') {
                if (mark) sb_c(b, QM);
                sb_c(b, nx); p += 2; continue;
            }
        }
        if (c == '$') { p = exp_dollar(b, p, (u8)(dq || hd), mark); continue; }
        if (dq && mark) sb_c(b, QM);
        sb_c(b, c); ++p;
    }
}

static NOINLINE char *unmark_ip(char *s)
{
    char *r = s, *w = s;
    while (*r) { if (*r == QE) { ++r; continue; } if (*r == QM && r[1]) ++r; *w++ = *r++; }
    *w = 0; return s;
}
static NOINLINE char *expand_nosplit(const char *w, u8 hd)
{
    SB b; char *raw; sb_init(&b); expand_into(&b, w, hd);
    raw = sb_take(&b); return hd ? raw : unmark_ip(raw);
}

static void add_arg(char **av, int *ac, char *v) { if (*ac < MAX_ARGS) av[(*ac)++] = v; else free(v); }

static struct { const char *base, *dir; char **av; int *ac; u8 has_sl; } gctx;
static NOINLINE void glob_cb(const char *nm)
{
    if ((nm[0] == '.' && gctx.base[0] != '.') || !pmatch(gctx.base, nm)) return;
    if (gctx.has_sl) {
        u16 dl = (u16)strlen(gctx.dir), nl = (u16)strlen(nm);
        char *r = xmalloc((u16)(dl + nl + 2));
        strcpy(r, gctx.dir); if (r[dl - 1] != '/') r[dl++] = '/';
        strcpy(r + dl, nm); add_arg(gctx.av, gctx.ac, r);
    } else add_arg(gctx.av, gctx.ac, xstrdup(nm));
}

static char gpat[128];
static NOINLINE void glob_field(const char *m, char **av, int *ac)
{
    u8 has_glob = 0, pn = 0; const char *p; char *sl;
    int s0 = *ac, i, j;
    for (p = m; *p && pn < 125; ++p) {
        if (*p == QE) continue;
        if (*p == QM && p[1]) { gpat[pn++] = '\\'; gpat[pn++] = p[1]; ++p; continue; }
        if (*p == '*' || *p == '?' || *p == '[') has_glob = 1;
        gpat[pn++] = *p;
    }
    gpat[pn] = 0;
    if (has_glob) {
        sl = strrchr(gpat, '/');
        if (sl) { *sl = 0; gctx.dir = (sl == gpat) ? "/" : gpat; gctx.base = sl + 1; gctx.has_sl = 1; }
        else { gctx.dir = "."; gctx.base = gpat; gctx.has_sl = 0; }
        gctx.av = av; gctx.ac = ac;
        dir_walk(gctx.dir, glob_cb);
    }
    if (*ac == s0) { add_arg(av, ac, unmark_ip(xstrdup(m))); return; }
    for (i = s0; i < *ac; ++i)
        for (j = i + 1; j < *ac; ++j)
            if (strcmp(av[i], av[j]) > 0) { char *t = av[i]; av[i] = av[j]; av[j] = t; }
}

static NOINLINE void expand_words(char **words, u8 nw, char **av, int *ac)
{
    const char *ifs = vget("IFS"); u8 w;
    if (!ifs) ifs = " \t\n";
    for (w = 0; w < nw; ++w) {
        SB b; char *m; const char *p; u8 fn = 0, has = 0;
        sb_init(&b); expand_into(&b, words[w], 0); m = sb_take(&b);
        if (!*ifs) { if (*m) glob_field(m, av, ac); free(m); continue; }
        for (p = m; *p; ++p) {
            if (*p == QE) { has = 1; continue; }
            if (*p == QM && p[1]) { if (fn < 253) { fbuf[fn++] = QM; fbuf[fn++] = p[1]; } has = 1; ++p; continue; }
            if (strchr(ifs, *p)) { if (has) { fbuf[fn] = 0; glob_field(fbuf, av, ac); fn = has = 0; } continue; }
            if (fn < 254) fbuf[fn++] = *p;
            has = 1;
        }
        if (has) { fbuf[fn] = 0; glob_field(fbuf, av, ac); }
        free(m);
    }
    av[*ac] = 0;
}

/* ---- Redirections & Spawn ---- */
typedef struct { u8 kind, fd, hexp; char *word; } Redir;
typedef struct { i8 fd, sav; } SvFd;
typedef struct { char *words[MAX_ARGS]; u8 nw; char *assigns[MAX_ASSIGN]; u8 na; Redir redirs[MAX_REDIR]; u8 nr; } SCmd;

#ifndef MSH_HOST
static char hd_tmps[4][16];
static u8 hd_ntmp;
static void clean_tmps(void) { while (hd_ntmp) unlink(hd_tmps[--hd_ntmp]); }
#else
static void clean_tmps(void) {}
#endif

static NOINLINE int open_hd(const Redir *r)
{
    static const char hx[] = "0123456789ABCDEF";
    char tmpl[12]; u8 k = (u8)(((u8)getpid() << 4) | (hd_seq++ & 15));
    char *body = r->hexp ? expand_nosplit(r->word ? r->word : "", 1) : xstrdup(r->word ? r->word : "");
    int fd;
    strcpy(tmpl, "/tmp/HD00"); tmpl[7] = hx[k >> 4]; tmpl[8] = hx[k & 15];
    fd = open(tmpl, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) { free(body); return -1; }
#ifndef MSH_HOST
    {
        char *p = body;
        while (*p) { *p = (char)((*p == '\n' ? '\r' : *p) | 0x80); ++p; }
        outn(fd, body, (u16)(p - body));
        if (hd_ntmp < 4) strcpy(hd_tmps[hd_ntmp++], tmpl);
    }
#else
    outs(fd, body); unlink(tmpl);
#endif
#ifndef MSH_HOST
    /* A2-839: rewind by reopen -- SET_MARK rejects OFT_VFS fds,
     * so msh_seek16(fd,0) silently failed post-cutover and the
     * child read EOF at the heredoc fd. */
    free(body); close(fd); fd = open(tmpl, O_RDONLY); return fd;
#else
    free(body); lseek(fd, 0, SEEK_SET); return fd;
#endif
}

static NOINLINE void restore_sv(SvFd *sv, u8 n)
{
    while (n--) { if (sv[n].sav >= 0) { dup2(sv[n].sav, sv[n].fd); close(sv[n].sav); } else close(sv[n].fd); }
    clean_tmps();
}

static NOINLINE int open_redir(const Redir *r, i8 *dup_src)
{
    char *t; int fd;
    if (r->kind == 5) return open_hd(r);
    t = expand_nosplit(r->word, 0);
    if (r->kind == 3 || r->kind == 4) {
        if (streq(t, "-")) { free(t); return -2; }
        *dup_src = (i8)parse_int(t); free(t); return -3;
    }
    fd = open(t, r->kind == 0 ? O_RDONLY : (O_WRONLY | O_CREAT | (r->kind == 2 ? O_APPEND : O_TRUNC)), 0666);
    if (fd < 0) err2(t, ": cannot open");
    free(t); return fd;
}

static NOINLINE i8 apply_redirs(Redir *rs, u8 nr, SvFd *sv, u8 *nsv)
{
    u8 i;
    for (i = 0; i < nr; ++i) {
        Redir *r = &rs[i]; i8 ds = 0; int fd;
        if (sv && *nsv < 8) {
            u8 k, seen = 0;
            for (k = 0; k < *nsv; ++k) if (sv[k].fd == (i8)r->fd) seen = 1;
            if (!seen) { sv[*nsv].fd = (i8)r->fd; sv[*nsv].sav = (i8)dup(r->fd); ++(*nsv); }
        }
        fd = open_redir(r, &ds);
        if (fd == -1) return -1;
        if (fd == -2) { close(r->fd); continue; }
        if (fd == -3) { fd = dup(ds); if (fd < 0) { err2("bad fd", ""); return -1; } }
        if (fd != r->fd) { dup2(fd, r->fd); close(fd); }
    }
    return 0;
}

static struct { i8 in_fd, out_fd, c1; Redir *rs; u8 nr; } sp_ctx;
#if !defined(MSH_HOST) || defined(MSH_TEST_MAIN)
#ifdef MSH_TEST_MAIN
#define MAUX_FDACT_END   0
#define MAUX_FDACT_DUP   1
#define MAUX_FDACT_CLOSE 2
#endif
static u8 fd_acts[37], fd_na, fd_cmap[8];
static int fd_opens[6];
static u8 fd_nopen;
static NOINLINE void add_act(u8 op, u8 dst, u8 src)
{
    if (fd_na <= 33) { fd_acts[fd_na++] = op; fd_acts[fd_na++] = dst; fd_acts[fd_na++] = src; }
}
static NOINLINE void add_dupclose(u8 dst, u8 src) { add_act(MAUX_FDACT_DUP, dst, src); add_act(MAUX_FDACT_CLOSE, src, 0); }

/* A2-1160: build the child's fdaction list from sp_ctx. The kernel resolves
 * a FDACT_DUP's SOURCE against the PARENT's table as of spawn() time --
 * never against a fd an earlier action in the same list just created
 * (inc/sc.fdact.equ; PRC_FDACTIONS in src/kernel/procfile2.s). A naive
 * `2>&1` would therefore emit DUP(target=2, source=1) and copy the SHELL's
 * stdout: `CMD > FILE 2>&1` sent stderr to the console (A2-1158).
 * fd_cmap[k] tracks the PARENT fd the child's fd k names as of this point
 * in the left-to-right walk -- sh's CHILDMAP (src/bin/shblt2.s
 * BLD_FDCTS_STG) -- so `N>&M` emits DUP(target=N, source=fd_cmap[M]).
 * 0xFF marks a child fd closed by `N>&-`; the kernel then rejects the
 * spawn, which is the right answer for a dup of a closed fd.
 * OUT: 0, records in fd_acts[0..fd_na), END at fd_na, opened fds in
 * fd_opens[]; -1, nothing left open. */
static NOINLINE i8 build_fdacts(void)
{
    u8 k, i;
    fd_na = 0; fd_nopen = 0;
    if (sp_ctx.c1 >= 0) add_act(MAUX_FDACT_CLOSE, (u8)sp_ctx.c1, 0);
    for (k = 0; k < 8; ++k) fd_cmap[k] = k;
    if (sp_ctx.in_fd >= 0 && sp_ctx.in_fd != 0) { add_dupclose(0, (u8)sp_ctx.in_fd); fd_cmap[0] = (u8)sp_ctx.in_fd; }
    if (sp_ctx.out_fd >= 0 && sp_ctx.out_fd != 1) { add_dupclose(1, (u8)sp_ctx.out_fd); fd_cmap[1] = (u8)sp_ctx.out_fd; }
    for (i = 0; i < sp_ctx.nr; ++i) {
        Redir *r = &sp_ctx.rs[i]; i8 ds = 0; int fd = open_redir(r, &ds);
        if (fd == -1) goto fail;
        if (fd == -2) { add_act(MAUX_FDACT_CLOSE, r->fd, 0); if (r->fd < 8) fd_cmap[r->fd] = 0xFF; continue; }
        if (fd == -3) {
            u8 src = (ds >= 0 && ds < 8) ? fd_cmap[(u8)ds] : (u8)ds;
            add_act(MAUX_FDACT_DUP, r->fd, src);
            if (r->fd < 8) fd_cmap[r->fd] = src;
            continue;
        }
        if (fd_nopen < 6) fd_opens[fd_nopen++] = fd;
        if (fd != r->fd) add_dupclose(r->fd, (u8)fd);
        if (r->fd < 8) fd_cmap[r->fd] = (u8)fd;
    }
    fd_acts[fd_na] = MAUX_FDACT_END;
    return 0;
fail:
    while (fd_nopen) close(fd_opens[--fd_nopen]);
    return -1;
}
#endif

static NOINLINE pid_t spawn_ext(const char *path, char **argv, char **envp)
{
#ifndef MSH_HOST
    pid_t pid;
    if (build_fdacts() < 0) return -1;
    pid = maux_spawn(path, argv, fd_na ? fd_acts : 0, envp);
    if (pid < 0 && errno == EINTR) returning = 1;   /* ^C while it loaded */
    while (fd_nopen) close(fd_opens[--fd_nopen]);
    return pid;
#else
    pid_t pid = fork();
    if (pid <= 0) {
        if (pid < 0) return -1;
        if (sp_ctx.c1 >= 0) close(sp_ctx.c1);
        if (sp_ctx.in_fd >= 0 && sp_ctx.in_fd != 0) { dup2(sp_ctx.in_fd, 0); close(sp_ctx.in_fd); }
        if (sp_ctx.out_fd >= 0 && sp_ctx.out_fd != 1) { dup2(sp_ctx.out_fd, 1); close(sp_ctx.out_fd); }
        if (apply_redirs(sp_ctx.rs, sp_ctx.nr, 0, 0) < 0) _exit(1);
        execve(path, argv, envp); _exit(126);
    }
    return pid;
#endif
}

/* ^C on the console signals only the job the shell has declared
 * (SYS_TCSETFG: a count and its children's pids). The interactive shell
 * declares the child it waits for; the kernel forgets reaped pids. In a
 * pipeline the producers are waited first, and the rest then see EOF. */
static NOINLINE void fg_job(pid_t pid)
{
#ifndef MSH_HOST
    static u8 job[4] = { 1 };    /* SYS_TCSETFG parm: count, pid0..2 */
    if (!is_tty) return;
    job[1] = (u8)pid;
    maux_syscall(17, job);
#else
    (void)pid;
#endif
}

static NOINLINE int wait_one(pid_t pid)
{
    int st = 0;
    fg_job(pid);
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return 127;
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (is_tty && (st & 0x7F) == 2) returning = 1;  /* ^C: drop the line */
    return 128;
}
static NOINLINE void add_job(pid_t pid)
{
    u8 i; last_bg = pid;
    for (i = 0; i < MAX_JOBS; ++i) if (!jpids[i]) { jpids[i] = pid; return; }
}
static NOINLINE void reap_jobs(void)
{
    u8 i; int st;
    for (i = 0; i < MAX_JOBS; ++i)
        if (jpids[i] && waitpid(jpids[i], &st, WNOHANG) > 0) jpids[i] = 0;
}

/* ---- Builtins (LC) ---- */
enum {
    BI_COLON, BI_TRUE, BI_FALSE, BI_CD, BI_EXPORT, BI_UNSET,
    BI_SET, BI_SHIFT, BI_EXIT, BI_RET, BI_BRK, BI_CONT, BI_EVAL, BI_DOT,
    BI_READ, BI_TEST, BI_WAIT, BI_EXEC
};
static const char bi_names[] =
    ":\0true\0false\0cd\0export\0unset\0set\0shift\0exit\0return\0"
    "break\0continue\0eval\0.\0read\0test\0wait\0exec\0";

static NOINLINE i8 find_builtin(const char *s)
{
    const char *p = bi_names; i8 id = 0;
    if (s[0] == '[' && !s[1]) return BI_TEST;
    while (*p) { if (streq(s, p)) return id; p += strlen(p) + 1; ++id; }
    return -1;
}

static LC_CODE int bi_test(int ac, char **av)
{
    int n = ac - 1; u8 neg = 0, r = 0, ne = 0; const char *a, *op, *b; i8 fk;
    if (av[0][0] == '[') { if (n < 1 || !streq(av[n], "]")) return 2; --n; }
    ++av;
    while (n > 0 && av[0][0] == '!' && !av[0][1]) { neg = (u8)!neg; ++av; --n; }
    if (n == 1) r = (u8)(*av[0] != 0);
    else if (n == 2 && av[0][0] == '-') {
        char c = av[0][1]; b = av[1];
        if (c == 'z') r = (u8)(*b == 0);
        else if (c == 'n') r = (u8)(*b != 0);
        /* A2-1606: `test -t FD` -- the POSIX tty predicate (PTY slaves
         * included, see sdk/maux/common/fdops.c). */
        else if (c == 't' && !av[0][2]) r = (u8)(isatty(parse_int(b)) > 0);
        else { fk = file_kind(b, &ne); r = (u8)(c == 'f' ? fk == 1 : c == 'd' ? fk == 2 : c == 's' ? (fk > 0 && ne) : fk > 0); }
    } else if (n >= 3) {
        a = av[0]; op = av[1]; b = av[2];
        if (op[0] == '=') r = streq(a, b);
        else if (op[0] == '!') r = (u8)!streq(a, b);
        else if (op[0] == '-') {
            int x = parse_int(a), y = parse_int(b); char c1 = op[1], c2 = op[2];
            r = (u8)(c1 == 'e' ? x == y : c1 == 'n' ? x != y :
                     c1 == 'l' ? (c2 == 't' ? x < y : x <= y) :
                     c1 == 'g' ? (c2 == 't' ? x > y : x >= y) : 0);
        }
    }
    return (r ^ neg) ? 0 : 1;
}

static LC_CODE int bi_read(int ac, char **av)
{
    u8 n = 0; int i = 1; char ch, *p;
    if (i < ac && streq(av[i], "-r")) ++i;
    for (;;) {
        if (read(0, &ch, 1) <= 0) { if (!n) return 1; break; }
        if (ch == '\r') continue;
        if (ch == '\n') break;
        if (n < 254) fbuf[n++] = ch;
    }
    fbuf[n] = 0; p = fbuf;
    if (i >= ac) vset("REPLY", p, 0);
    else for (; i < ac; ++i) {
        while (is_ws(*p)) ++p;
        if (i == ac - 1) { u8 l = (u8)strlen(p); while (l && is_ws(p[l - 1])) p[--l] = 0; vset(av[i], p, 0); }
        else { char *st = p; while (*p && !is_ws(*p)) ++p; if (*p) *p++ = 0; vset(av[i], st, 0); }
    }
    return 0;
}

static LC_CODE int run_builtin(i8 id, int ac, char **av)
{
    int i;
    switch (id) {
    case BI_COLON: case BI_TRUE: return 0;
    case BI_FALSE: return 1;
    case BI_CD: {
        const char *d = ac > 1 ? av[1] : vget("HOME");
        if (!d || !*d) d = "/";
        if (chdir(d) < 0) { err2("cd: ", d); return 1; }
        return 0;
    }
    case BI_EXPORT:
        if (ac == 1) { Var *v; for (v = vars; v; v = v->next) if (v->exp) { outs(1, v->kv); outn(1, "\n", 1); } return 0; }
        for (i = 1; i < ac; ++i) { char *eq = strchr(av[i], '='); if (eq) vset_kv(av[i], (u16)(eq - av[i]), 1); else vset(av[i], 0, 1); }
        return 0;
    case BI_UNSET: for (i = 1; i < ac; ++i) vunset(av[i]); return 0;
    case BI_SET:
        if (ac > 1 && (av[1][0] == '-' || av[1][0] == '+') && av[1][1] == 'e') opt_e = (u8)(av[1][0] == '-');
        return 0;
    case BI_SHIFT: { int n = ac > 1 ? parse_int(av[1]) : 1; if (n < 0 || n > pos_ac) return 1; pos_av += n; pos_ac -= n; return 0; }
    case BI_EXIT: case BI_RET: {
        int c = ac > 1 ? parse_int(av[1]) : last_rc;
        if (id == BI_RET && func_dep) { returning = 1; ret_code = c; } else { exiting = 1; exit_code = c; }
        return c;
    }
    case BI_BRK: case BI_CONT:
        if (loop_dep) { u8 n = (u8)(ac > 1 ? parse_int(av[1]) : 1); if (id == BI_BRK) brk_n = n; else cont_n = n; }
        return 0;
    case BI_EVAL: {
        SB b; int r; if (ac < 2) return 0;
        sb_init(&b); for (i = 1; i < ac; ++i) { if (i > 1) sb_c(&b, ' '); sb_s(&b, av[i]); }
        r = eval_str_top(b.d); free(b.d); return r;
    }
    case BI_DOT: {
        int fd, r; char *src; if (ac < 2) return 1;
        fd = open(av[1], O_RDONLY); if (fd < 0) { err2(".: ", av[1]); return 1; }
        src = slurp_fd(fd); close(fd); r = eval_str_top(src); free(src); return r;
    }
    case BI_READ: return bi_read(ac, av);
    case BI_TEST: return bi_test(ac, av);
    case BI_WAIT: {
        int rc = 0; u8 j;
        if (ac == 1) {
            for (j = 0; j < MAX_JOBS; ++j) if (jpids[j]) { wait_one(jpids[j]); jpids[j] = 0; }
            while (waitpid(-1, 0, 0) > 0) {}
            return 0;
        }
        for (i = 1; i < ac; ++i) {
            pid_t p = (pid_t)parse_int(av[i]);
            rc = p > 0 ? wait_one(p) : 127;
            for (j = 0; j < MAX_JOBS; ++j) if (jpids[j] == p) jpids[j] = 0;
        }
        return rc;
    }
    default: return 0;
    }
}

/* ---- Syntax scanner ---- */
/* A2-1944 (F1): a reserved word counts only in command position -- after a
 * separator or then/do/else/elif/{/! -- never as an argument (`echo for`
 * used to swallow the rest of the script as an unterminated loop). */
/* A2-1968: deliberately NOT NOINLINE -- inlining this into kw_at's call
 * sites is 36 B smaller, and the consolidated msh is over the $BE00
 * cold-load ceiling without it (the scan is per-keyword, not per-byte). */
static u8 cmd_pos(const char *base, const char *q)
{
    const char *t; u8 n, i; char c; u16 off;
    do { if (q == base) return 1; c = *--q; } while (is_ws(c));
    if (c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '\n') return 1;
    off = (u16)(q - base);
    for (t = "\4then\2do\4else\4elif\1{\1!"; (n = (u8)*t); t += n + 1) {
        if (n > off + 1) continue;
        for (i = 0; i < n && q[1 - n + i] == t[1 + i]; ++i) {}
        if (i == n && (n == off + 1 || is_sep(q[-n]))) return 1;
    }
    return 0;
}

static NOINLINE u8 kw_at(const char *base, const char *p, const char *kw)
{
    u16 kl = (u16)strlen(kw);
    return (u8)((p == base || is_sep(p[-1])) && !strncmp(p, kw, kl) && is_sep(p[kl]) &&
                ((kw[0] == 'i' && kw[1] == 'n') || cmd_pos(base, p)));
}

static NOINLINE u8 compound_kind(const char *base, const char *p)
{
    const char *t; u8 k = 3;
    if (*p == '(') return 1;
    if (*p == '{' && is_sep(p[1])) return 2;
    for (t = "if\0while\0until\0for\0case\0"; *t; t += strlen(t) + 1, ++k)
        if (kw_at(base, p, t)) return k;
    return 0;
}

static NOINLINE char *skip_qcmt(char *base, char *p)
{
    if (*p == '\'' || *p == '"' || *p == '\\' || *p == '`' || (*p == '$' && (p[1] == '(' || p[1] == '{'))) return (char *)skip_atom(p);
    if (*p == '#' && (p == base || is_sep(p[-1]))) { while (*p && *p != '\n') ++p; return p; }
    return 0;
}

static NOINLINE char *skip_compound(char *base, char *p)
{
    u8 k = compound_kind(base, p), d = 1, c;
    if (!k) return p;
    ++p; /* A2-1944: a keyword's 2nd char never starts a keyword match */
    while (*p && d) {
        char *nx = skip_qcmt(base, p); if (nx) { p = nx; continue; }
        if (k == 1) { if (*p == '(') ++d; else if (*p == ')') --d; }
        else if (k == 2) {
            if ((p == base || is_sep(p[-1])) && is_sep(p[1])) {
                if (*p == '{') ++d; else if (*p == '}') --d;
            }
        } else if ((c = compound_kind(base, p)) == k || ((u8)(k - 4) < 3 && (u8)(c - 4) < 3)) ++d;
        else if (kw_at(base, p, k == 3 ? "fi" : k == 7 ? "esac" : "done")) {
            p += (k == 3 ? 2 : 4); --d; continue;
        }
        ++p;
    }
    return p;
}

static NOINLINE char *scan_skip(char *base, char *p)
{
    char *nx = skip_qcmt(base, p);
    return nx ? nx : (compound_kind(base, p) ? skip_compound(base, p) : 0);
}

static NOINLINE char *find_kw(char *base, char *p, const char *kw)
{
    while (*p) {
        if (kw_at(base, p, kw)) return p;
        { char *nx = scan_skip(base, p); if (nx) { p = nx; continue; } }
        ++p;
    }
    return p;
}

static NOINLINE char *trim_str(char *s, char **out_end)
{
    char *e;
    while (*s && (is_ws(*s) || *s == '\n' || *s == ';')) ++s;
    e = s + strlen(s);
    while (e > s && (is_ws(e[-1]) || e[-1] == '\n')) --e;
    if (out_end) *out_end = e;
    return s;
}

static NOINLINE void free_scmd(SCmd *sc)
{
    u8 i;
    for (i = 0; i < sc->nw; ++i) free(sc->words[i]);
    for (i = 0; i < sc->na; ++i) free(sc->assigns[i]);
    for (i = 0; i < sc->nr; ++i) free(sc->redirs[i].word);
}

static NOINLINE char *read_word(const char **pp)
{
    const char *p = *pp, *st;
    while (is_ws(*p)) ++p;
    st = p;
    while (*p && !strchr(" \t\n<>#;&|", *p))
        p = skip_atom(p);
    *pp = p;
    return p > st ? xstrndup(st, (u16)(p - st)) : 0;
}

static NOINLINE const char *read_hd_body(const char *q, const char *dl, SB *out)
{
    u16 dlen = (u16)strlen(dl);
    while (*q) {
        const char *ls = q, *le;
        while (*q && *q != '\n') ++q;
        le = q; if (*q) ++q;
        if ((u16)(le - ls) == dlen && !memcmp(ls, dl, dlen)) break;
        if (out) { sb_n(out, ls, (u16)(le - ls)); sb_c(out, '\n'); }
    }
    return q;
}

static NOINLINE i8 parse_scmd(char *s, SCmd *sc)
{
    const char *p = s, *nl; char sv, *hdd = 0; u8 hdi = 0;
    memset(sc, 0, sizeof(SCmd));
    while (*p && *p != '\n' && !(*p == '#' && (p == s || is_ws(p[-1])))) p = skip_atom(p);
    nl = p; sv = *nl; *(char *)nl = 0;
    p = s;
    while (*p) {
        i8 fd = -1;
        while (is_ws(*p)) ++p;
        if (!*p || *p == '#') break;
        if (*p >= '0' && *p <= '7' && (p[1] == '<' || p[1] == '>')) fd = (i8)(*p++ - '0');
        if (*p == '<' || *p == '>') {
            Redir *r = &sc->redirs[sc->nr < MAX_REDIR ? sc->nr++ : MAX_REDIR - 1];
            char c = *p++, *w;
            memset(r, 0, sizeof(Redir));
            r->fd = (u8)(fd >= 0 ? fd : (c == '<' ? 0 : 1));
            if (*p == c) { ++p; r->kind = (u8)(c == '<' ? 5 : 2); }
            else if (*p == '&') { ++p; r->kind = (u8)(c == '<' ? 3 : 4); }
            else r->kind = (u8)(c == '>' ? 1 : 0);
            if (!(w = read_word(&p))) { *(char *)nl = sv; free(hdd); err2("syntax", ": redir"); return -1; }
            if (r->kind == 5) {
                r->hexp = (u8)!(strchr(w, '\'') || strchr(w, '"') || strchr(w, '\\'));
                free(hdd); hdi = (u8)(sc->nr - 1); hdd = expand_nosplit(w, 0); free(w);
            } else r->word = w;
            continue;
        }
        {
            char *w = read_word(&p);
            if (!w) { ++p; continue; }
            if (!sc->nw) {
                char *eq = strchr(w, '=');
                if (eq && valid_name(w, eq)) { if (sc->na < MAX_ASSIGN) sc->assigns[sc->na++] = w; else free(w); continue; }
            }
            if (sc->nw < MAX_ARGS) sc->words[sc->nw++] = w; else free(w);
        }
    }
    *(char *)nl = sv;
    if (hdd && *nl) {
        const char *q = nl; SB body; Redir *r = &sc->redirs[hdi];
        while (*q && *q != '\n') ++q;
        if (*q) ++q;
        sb_init(&body); read_hd_body(q, hdd, &body);
        r->word = sb_take(&body);
    }
    free(hdd);
    return 0;
}

static NOINLINE int exec_simple(char *s, i8 in_pipe, pid_t *pipe_pid)
{
    SCmd *sc = xmalloc(sizeof(SCmd));
    char **av = xmalloc((MAX_ARGS + 1) * sizeof(char *));
    int ac = 0, i, rc = 0; i8 bi;
    SvFd sv[MAX_REDIR]; u8 nsv = 0; Fn *fn; /* A2-835: was sv[8]; parser caps nr at MAX_REDIR, 8 stack bytes/level back */

    if (pipe_pid) *pipe_pid = -1;
    if (parse_scmd(s, sc) < 0) { rc = 2; goto done; }
    if (pipe_pid && !sc->nw) goto done;
    /* A2-1848: POSIX `VAR=val cmd`. For a program (not a builtin or
     * function, judged on the unexpanded name) the command runs as
     * `env NAME=val... cmd args`: the assignment words are expanded like
     * arguments (so quote a value with IFS characters: A="a b" cmd) and
     * /bin/env (src/bin/env.s, XCU env: operands shadow the inherited
     * environment, UTILITY resolved on PATH) applies it to that child
     * alone, so nothing reaches the shell's variables. A2-1832 found the
     * prefixes parsed and then dropped; an in-shell envp overlay cost
     * ~450-600 B of LLVM-MOS code against msh.real's 153 B under $BE00;
     * this costs 60 B. */
    if (sc->na && sc->nw && find_builtin(sc->words[0]) < 0 && !ffind(sc->words[0])) {
        av[ac++] = xstrdup("env");
        expand_words(sc->assigns, sc->na, av, &ac);
    }
    expand_words(sc->words, sc->nw, av, &ac);
    if (pipe_pid) {
        if (ac > 0 && find_builtin(av[0]) < 0 && !ffind(av[0])) {
            if (!find_cmd(av[0], cmd_path)) { err2(av[0], ": not found"); *pipe_pid = -2; }
            else {
                sp_ctx.rs = sc->redirs; sp_ctx.nr = sc->nr; build_envp();
                *pipe_pid = spawn_ext(cmd_path, av, env_tab);
                if (*pipe_pid < 0) *pipe_pid = -3;
            }
        }
        goto done;
    }
    if (ac == 0) {
        subst_dirty = 0;
        for (i = 0; i < sc->na; ++i) {
            char *eq = strchr(sc->assigns[i], '='), *val = expand_nosplit(eq + 1, 0);
            *eq = 0; vset(sc->assigns[i], val, 0); *eq = '='; free(val);
        }
        if (subst_dirty) rc = subst_rc;
        if (sc->nr) { if (apply_redirs(sc->redirs, sc->nr, sv, &nsv) < 0) rc = 1; restore_sv(sv, nsv); }
        goto done;
    }
    bi = find_builtin(av[0]);
    if (bi == BI_EXEC && !in_pipe) {
        if (apply_redirs(sc->redirs, sc->nr, 0, 0) < 0) rc = 1;
        else if (ac > 1) {
            if (!find_cmd(av[1], cmd_path)) { err2(av[1], ": not found"); rc = 127; }
            else { build_envp(); execve(cmd_path, av + 1, env_tab); rc = 126; }
        }
        goto done;
    }
    fn = ffind(av[0]);
    if (fn || bi >= 0) {
        if (sc->nr && apply_redirs(sc->redirs, sc->nr, sv, &nsv) < 0) rc = 1;
        else if (fn) {
            char **oav = pos_av; int oac = pos_ac;
            pos_av = ac > 1 ? av + 1 : 0; pos_ac = ac > 1 ? ac - 1 : 0;
            ++func_dep; rc = eval_str(fn->body); --func_dep;
            if (returning) { returning = 0; rc = ret_code; }
            pos_av = oav; pos_ac = oac;
        } else rc = run_builtin(bi, ac, av);
        restore_sv(sv, nsv);
    } else if (!find_cmd(av[0], cmd_path)) {
        err2(av[0], ": not found"); rc = 127;
    } else {
        pid_t p; build_envp();
        sp_ctx.in_fd = sp_ctx.out_fd = sp_ctx.c1 = -1; sp_ctx.rs = sc->redirs; sp_ctx.nr = sc->nr;
        p = spawn_ext(cmd_path, av, env_tab);
        rc = p >= 0 ? wait_one(p) : 126;
        if (p < 0 && !returning) err2("spawn: ", av[0]);
        clean_tmps();
    }
done:
    free_elems(av, ac); free(av); free_scmd(sc); free(sc);
    return rc;
}

static NOINLINE int eval_sub(char *s, char *e)
{
    char sv = *e; int rc; *e = 0; rc = eval_str(s); *e = sv; return rc;
}

/* A2-813/A2-815: fork-tail trampolines. Every NOINLINE
 * function in msh ends in a plyxN+rts epilogue walker
 * that pops a jsr-planted return frame. The A2-812 boot
 * proved the hazard is not eval_str/a_prec-specific:
 * exec_andor's walker ($226D) popped an inherited frame
 * ($233B) and BRK'd. Sibling-call optimization cannot be
 * disabled in llvm-mos (-fno-optimize-sibling-calls
 * verified inert; -O1/-Os/-O2 still jmp and overflow
 * $BE00), so entries reachable without a preceding jsr
 * in the same timeline go through an asm-barrier sink
 * trampoline that forces a real jsr. A2-815 constraint:
 * trampolines ONLY at fork-child _exit(f(...)) tails
 * (eval_sub_top, exec_cmd_top, exec_andor_top) plus the
 * A2-809/A2-811 outermost entries (eval_str_top,
 * a_prec_top). Normal chain sites stay direct jsr: the
 * A2-813 sweep's normal-site trampolines shifted parent
 * stack depth on the cmd-subst path and regressed the
 * pre suite at subst #3 (A2-814); fork-site trampolines
 * change only fork-child depth, never the parent's.
 * check-eval-frame censuses all walker epilogues and
 * asserts jsr-only entry plus this site discipline. */
static NOINLINE int eval_sub_top(char *s, char *e)
{
    int rc = eval_sub(s, e);
    __asm__ volatile("" ::: "memory");
    return rc;
}

static LC_CODE int exec_case(char *s, char *end)
{
    char *lim = end - 4, svl = *lim, *p, *rw, *val; const char *cp = s + 4; int rc = 0;
    *lim = 0; rw = read_word(&cp); val = rw ? expand_nosplit(rw, 0) : xstrdup(""); free(rw);
    p = find_kw(s, (char *)cp, "in"); if (*p) p += 2;
    while (*p) {
        char *ps, *pe, *bs, *be, *q; u8 matched = 0;
        while (*p && (is_ws(*p) || *p == '\n' || *p == '(')) ++p;
        if (!*p) break;
        ps = p; while (*p && *p != ')') ++p;
        pe = p; if (*p) ++p;
        bs = p;
        while (*p && !(p[0] == ';' && p[1] == ';')) { char *nx = scan_skip(s, p); p = nx ? nx : p + 1; }
        be = p; if (p[0] == ';' && p[1] == ';') p += 2;
        for (q = ps; q <= pe; ) {
            char *t0 = q; char svq, *te, *ts, *pat;
            while (q < pe && *q != '|') ++q;
            svq = *q; *q = 0; ts = trim_str(t0, &te); *te = 0;
            pat = expand_nosplit(ts, 0); *q = svq;
            if (pmatch(pat, val)) matched = 1;
            free(pat); ++q;
        }
        if (matched) { rc = eval_sub(bs, be); break; }
    }
    free(val); *lim = svl; return rc;
}

static LC_CODE int exec_cmd(char *s, i8 in_pipe)
{
    char *en, *end; u8 k, nsv = 0; int rc = 0;
    SvFd sv[MAX_REDIR]; SCmd *rsc = 0; char sv_en; /* A2-835: was sv[8], see exec_simple */

    s = trim_str(s, &en); if (s >= en) return 0;
    sv_en = *en; *en = 0;
    {
        char *p = s; while (is_id(*p)) ++p;
        if (valid_name(s, p)) {
            char *q = p; while (is_ws(*q)) ++q;
            if (q[0] == '(' && q[1] == ')') {
                char *nm = xstrndup(s, (u16)(p - s));
                q += 2; while (is_ws(*q) || *q == '\n') ++q;
                fset(nm, q); free(nm); *en = sv_en; return 0;
            }
        }
    }
    k = compound_kind(s, s);
    if (!k) { rc = exec_simple(s, in_pipe, 0); *en = sv_en; return rc; }

    end = skip_compound(s, s);
    if (*end) {
        char *re, *rs = trim_str(end, &re);
        if (rs < re) {
            rsc = xmalloc(sizeof(SCmd));
            if (parse_scmd(rs, rsc) < 0 || apply_redirs(rsc->redirs, rsc->nr, sv, &nsv) < 0) {
                restore_sv(sv, nsv); free_scmd(rsc); free(rsc); *en = sv_en; return 1;
            }
        }
    }
    if (k == 1) {
        pid_t p = msh_fork();
        if (p < 0) rc = 1;
        else if (p == 0) { is_tty = 0; _exit(eval_sub_top(s + 1, end - 1)); }
        else rc = wait_one(p);
    } else if (k == 2) {
        rc = eval_sub(s + 1, end - 1);
    } else if (k == 7) {
        rc = exec_case(s, end);
    } else {
        char *lim = end - (k == 3 ? 2 : 4), svl = *lim; *lim = 0;
        if (k == 3) {
            char *p = s + 2;
            while (*p) {
                char *th = find_kw(s, p, "then"), *el, *es, *br; if (!*th) break;
                { u8 oc = in_cond; in_cond = 1; rc = eval_sub(p, th); in_cond = oc; }
                p = th + 4; el = find_kw(s, p, "elif"); es = find_kw(s, p, "else"); br = el < es ? el : es;
                if (rc == 0) { rc = eval_sub(p, br); break; }
                rc = 0;
                if (el < es && *el) { p = el + 4; continue; }
                if (*es) rc = eval_str(es + 4);
                break;
            }
        } else if (k == 4 || k == 5) {
            char *dp = find_kw(s, s + 5, "do");
            if (*dp) {
                ++loop_dep;
                while (!exiting && !returning) {
                    u8 oc = in_cond; int cr;
                    in_cond = 1; cr = eval_sub(s + 5, dp); in_cond = oc;
                    if (k == 4 ? cr != 0 : cr == 0) break;
                    rc = eval_str(dp + 2);
                    if (brk_n) { --brk_n; break; }
                    if (cont_n) { if (--cont_n) break; }
                }
                --loop_dep;
            }
        } else {
            const char *cp = s + 3; char *vn = read_word(&cp), *dp = find_kw(s, (char *)cp, "do");
            if (vn && *dp) {
                char **av = xmalloc((MAX_ARGS + 1) * sizeof(char *)); int ac = 0, i; char *p = (char *)cp;
                while (p < dp && (is_ws(*p) || *p == '\n' || *p == ';')) ++p;
                if (kw_at(s, p, "in")) {
                    char **ws = xmalloc(MAX_ARGS * sizeof(char *)); u8 nw = 0; const char *wp = p + 2; char *we = p + 2, svw;
                    while (we < dp && *we != ';' && *we != '\n') we = (char *)skip_atom(we);
                    svw = *we; *we = 0;
                    while (*wp && nw < MAX_ARGS) { char *w = read_word(&wp); if (!w) break; ws[nw++] = w; }
                    *we = svw; expand_words(ws, nw, av, &ac); free_elems(ws, nw); free(ws);
                } else for (i = 0; i < pos_ac && ac < MAX_ARGS; ++i) av[ac++] = xstrdup(pos_av[i]);
                ++loop_dep;
                for (i = 0; i < ac && !exiting && !returning; ++i) {
                    vset(vn, av[i], 0); rc = eval_str(dp + 2);
                    if (brk_n) { --brk_n; break; }
                    if (cont_n) { if (--cont_n) break; }
                }
                --loop_dep; free_elems(av, ac); free(av);
            }
            free(vn);
        }
        *lim = svl;
    }
    if (rsc) { restore_sv(sv, nsv); free_scmd(rsc); free(rsc); }
    *en = sv_en; return rc;
}

static LC_CODE int exec_cmd_top(char *s, i8 in_pipe)
{
    int rc = exec_cmd(s, in_pipe);
    __asm__ volatile("" ::: "memory");
    return rc;
}

static char *p_st[MAX_PIPE], *p_se[MAX_PIPE];
static pid_t p_pids[MAX_PIPE];

static NOINLINE int exec_pipe(char *s)
{
    char *en, *p; u8 neg = 0, nst = 0, nsp = 0, i; i8 prev_r = -1;
    int rc = 0; char sv_en;

    s = trim_str(s, &en); if (s >= en) return 0;
    sv_en = *en; *en = 0;
    if (kw_at(s, s, "!")) { neg = 1; s = trim_str(s + 1, &en); }
    p = s; p_st[0] = s;
    while (*p) {
        char *nx = scan_skip(s, p); if (nx) { p = nx; continue; }
        if (*p == '|' && p[1] != '|' && nst < MAX_PIPE - 1) { p_se[nst++] = p; p_st[nst] = ++p; continue; }
        ++p;
    }
    p_se[nst++] = p;
    if (nst == 1) {
        u8 oc = in_cond; if (neg) in_cond = 1;
        rc = exec_cmd(s, 0); in_cond = oc;
    } else {
        for (i = 0; i < nst; ++i) {
            int pfd[2]; u8 last = (u8)(i == nst - 1); pid_t dp = -1;
            char sv = *p_se[i], *ce, *cs; *p_se[i] = 0;
            pfd[0] = pfd[1] = -1;
            if (!last && pipe(pfd) < 0) { *p_se[i] = sv; err2("pipe", ": fail"); rc = 1; break; }
            cs = trim_str(p_st[i], &ce);
            if (cs < ce && !compound_kind(cs, cs)) {
                sp_ctx.in_fd = prev_r; sp_ctx.out_fd = (i8)(last ? -1 : pfd[1]); sp_ctx.c1 = (i8)(last ? -1 : pfd[0]);
                exec_simple(cs, 1, &dp);
            }
            if (dp == -1) {
                dp = msh_fork();
                if (dp < 0) { *p_se[i] = sv; if (pfd[0] >= 0) close(pfd[0]); if (pfd[1] >= 0) close(pfd[1]); rc = 1; break; }
                if (dp == 0) {
                    if (prev_r >= 0) { dup2(prev_r, 0); close(prev_r); }
                    if (!last) { close(pfd[0]); dup2(pfd[1], 1); close(pfd[1]); }
                    is_tty = 0; _exit(exec_cmd_top(p_st[i], 1));
                }
            }
            p_pids[nsp++] = dp; *p_se[i] = sv;
            if (prev_r >= 0) close(prev_r);
            if (!last) { close(pfd[1]); prev_r = (i8)pfd[0]; } else prev_r = -1;
        }
        if (prev_r >= 0) close(prev_r);
        for (i = 0; i < nsp; ++i) {
            int r = p_pids[i] > 0 ? wait_one(p_pids[i]) : (p_pids[i] == -2 ? 127 : 126);
            if (i == nst - 1) rc = r;
        }
        clean_tmps();
    }
    if (neg) rc = !rc;
    last_rc = rc;
    if (opt_e && rc && !in_cond && !neg) { exiting = 1; exit_code = rc; }
    *en = sv_en; return rc;
}

static NOINLINE int exec_andor(char *s)
{
    char *p = s, *seg = s; u8 prev = 0; int rc = 0;
    while (!exiting && !returning && !brk_n && !cont_n) {
        u8 op = 0;
        if (*p) {
            char *nx = scan_skip(s, p); if (nx) { p = nx; continue; }
            if (p[0] == '&' && p[1] == '&') op = 1;
            else if (p[0] == '|' && p[1] == '|') op = 2;
        }
        if (!*p || op) {
            if (!prev || (prev == 1 && rc == 0) || (prev == 2 && rc != 0)) {
                char sv = *p; u8 oc = in_cond; *p = 0; if (op) in_cond = 1;
                rc = exec_pipe(seg); in_cond = oc; *p = sv;
            }
            if (!*p) break;
            prev = op; p += 2; seg = p; continue;
        }
        ++p;
    }
    return rc;
}

static NOINLINE int exec_andor_top(char *s)
{
    int rc = exec_andor(s);
    __asm__ volatile("" ::: "memory");
    return rc;
}

static NOINLINE int eval_str(char *s)
{
    /* A2-835: stack-wrap guard. Boot2 trace: 6 nested eval levels at
     * ~30 B/level walked SP $F1->$39, then the ProDOS/VFS call chain
     * (~57 B) wrapped SP past $00 and corrupted live frames (wild
     * return to $2400). Refuse deeper nesting cleanly instead. Floor
     * $48 leaves 72 B for the deepest measured work chain. */
#ifndef MSH_HOST
    u8 sp;
    __asm__ volatile("tsx\n\ttxa" : "=a"(sp));
    if (sp < 0x48) return 2; /* silent: BIN+LC budget has no room for the message */
#endif
    char *p = s, *seg = s; int rc = 0;
    while (!exiting && !returning && !brk_n && !cont_n) {
        u8 bg = 0, sep = 0;
        if (*p) {
            char *nx = scan_skip(s, p); if (nx) { p = nx; continue; }
            if (*p == ';') sep = 1;
            else if (*p == '\n') {
                char *q = seg;
                while (q + 1 < p) {
                    if (*q == '\'' || *q == '"' || *q == '\\') { q = (char *)skip_atom(q); continue; }
                    if (q[0] == '<' && q[1] == '<') {
                        const char *dp = q + 2; char *dw, *dl, svp = *p;
                        if (*dp == '-') ++dp;
                        *p = 0; dw = read_word(&dp); *p = svp;
                        dl = dw ? expand_nosplit(dw, 0) : xstrdup(""); free(dw);
                        p = (char *)read_hd_body(p + 1, dl, 0); free(dl);
                        break;
                    }
                    ++q;
                }
                sep = 1;
            } else if (*p == '&') {
                if (p[1] == '&') { p += 2; continue; }
                if (p > s && (p[-1] == '>' || p[-1] == '<')) { ++p; continue; }
                bg = sep = 1;
            }
        }
        if (!*p || sep) {
            char sv = *p, *ce, *cs; *p = 0; cs = trim_str(seg, &ce);
            if (cs < ce) {
                if (bg) {
                    pid_t pid = msh_fork();
                    if (pid == 0) { is_tty = 0; _exit(exec_andor_top(cs)); }
                    else if (pid > 0) { add_job(pid); rc = last_rc = 0; }
                    else rc = 1;
                } else rc = exec_andor(cs);
            }
            *p = sv;
            if (!*p) break;
            if (*p == ';' || *p == '\n' || *p == '&') ++p;
            seg = p; continue;
        }
        ++p;
    }
    return rc;
}

/* A2-809: outermost eval_str entry trampoline. The post-cutover
 * P5POST child reached eval_str's epilogue with a stale return
 * frame ($0367 at $01F8/$01F9) -- no jsr $168F execution exists
 * in the child's complete trace segment, so the outermost
 * activation consumed stack residue instead of a caller frame
 * planted by main's jsr. Nested eval_str entries (exec_cmd,
 * eval_sub) plant fresh frames and are unaffected. Route every
 * outermost entry (main script/stdin/interactive, BI_EVAL,
 * BI_DOT, cmd-subst child) through this NOINLINE wrapper so the
 * inner eval_str is always entered by a live jsr whose return
 * frame its epilogue ply+rts can trust. */
static NOINLINE int eval_str_top(char *s)
{
    volatile int rc = eval_str(s);
    return rc;
}

/* ---- Interactive line editor + history + Tab completion (LC) ----
 * line_buf[0..ed_len) is the line, ed_pos the cursor (the terminal's, too: the
 * editor sends nothing but the text, BS to go left and a retype to go right, so
 * a VT100 and the //e's 40 or 80 columns show the same). Keys:
 *   ESC [ A / B   history up / down     $0B (the //e's Up arrow): up
 *   ESC [ D / C   cursor left / right   ^A start of line   ^E end of line
 *   Home: ESC [ H, ESC [ 1 ~, ESC O H    End: ESC [ F, ESC [ 4 ~, ESC O F
 *   Delete (forward): ESC [ 3 ~          any other ESC [ ... final, ESC O x: ignored
 *   $08 or $7F    delete before the cursor     ^U   kill the line
 *   $0D or $0A    enter                  TAB  complete (cursor at the end)
 * $08, $0A and $15 are also the //e's Left, Down and Right arrows: Left, Down and
 * Right of the //e are therefore not keys here (ANSI sequences are), and ^K is
 * the //e's Up arrow, so there is no kill-to-end. */
static MSH_ZP u8 ed_len, ed_pos;   /* A2-1029: 21/14 refs, address never taken */

static LC_CODE void hist_add(const char *ln)
{
    u8 i; if (!*ln || (hcnt && streq(hist[hcnt - 1], ln))) return;
    if (hcnt == MAX_HIST) { free(hist[0]); for (i = 1; i < MAX_HIST; ++i) hist[i - 1] = hist[i]; --hcnt; }
    hist[hcnt++] = xstrdup(ln);
}

/* TAB completion (A2-882): glob "word*" -- a first word with no '/' under
 * /bin -- and type in what all matches share. glob_field sorts, so that is the
 * common prefix of the first and last. A full match list (MAX_ARGS) may be a
 * truncated one, so it completes nothing. */
/* append a string to the edit line and echo it */
static NOINLINE void ed_type(const char *a)
{
    u8 n = (u8)strlen(a);
    if (ed_len + n >= MAX_LINE) return;
    strcpy(line_buf + ed_len, a); outn(1, a, n); ed_len += n; ed_pos = ed_len;
}

/* The match list uses the top half of the expansion buffer, which is idle
 * while a line is typed: no bss, and bss comes out of the heap. The word to
 * complete therefore has to fit below it. */
#ifdef MSH_HOST
static char *TABV[MAX_ARGS + 1];
#else
#define TABV ((char **)(void *)(fbuf + 128))
#endif
#ifndef MSH_HOST
_Static_assert(128 + (MAX_ARGS + 1) * sizeof(char *) <= sizeof fbuf, "TABV");
#endif
static int tabc;
static NOINLINE void tab_complete(void)
{
    static u8 st, n;                    /* static: much smaller 6502 code */
    char *a, *z;

    if (ed_len > 120) return;
    st = ed_len; n = 0;
    while (st && line_buf[st - 1] != ' ') --st;
    if (!st && !strchr(line_buf, '/')) { strcpy(fbuf, "/bin/"); n = 5; }
    strcpy(fbuf + n, line_buf + st);
    n = (u8)strlen(fbuf);
    fbuf[n] = '*'; fbuf[n + 1] = 0;
    tabc = 0;
    glob_field(fbuf, TABV, &tabc);
    if (tabc < MAX_ARGS && strcmp(TABV[0], fbuf)) {     /* itself: no match */
        a = TABV[0] + n; z = TABV[tabc - 1] + n;
        while (*a && *a == *z) { ++a; ++z; }
        *a = 0;
        ed_type(TABV[0] + n);
    }
    while (tabc) free(TABV[--tabc]);
}

#ifdef MSH_HOST
static struct termios saved_t;
static i8 tty_raw(u8 on)
{
    if (opt_i) return 0;       /* -i: the far end of the pipe edits nothing */
    if (on) { struct termios r; if (tcgetattr(0, &saved_t) < 0) return -1; r = saved_t; r.c_lflag &= (tcflag_t)~(ICANON | ECHO); tcsetattr(0, TCSANOW, &r); return 0; }
    tcsetattr(0, TCSANOW, &saved_t); return 0;
}
#else
static u8 saved_tm = 7;
static i8 tty_raw(u8 on)
{
    u8 p[2]; u16 r; p[0] = 0; p[1] = on ? 4 : saved_tm;
    if (opt_i) return 0;       /* -i (getty): fd 0 is a relay, not a console */
    r = maux_syscall_a(16, p); if (r & 0x100) return -1;
    if (on) saved_tm = (u8)(r & 0xFF);
    return 0;
}
#endif

/* A2-1921: a run of one character (BS moves, blank covers) is filled into
 * fbuf -- idle while a line is typed (TAB's match list is built and consumed
 * between keys) -- and written with one write(2), instead of one write per
 * byte through the /bin/msh PTY relay.  eon is the staged byte count; every
 * path flushes before returning and keeps eon + n <= 255 (ed_fix flushes
 * between its two runs, ed_bs before its BS run, ed_go stages from empty). */
static MSH_ZP u8 eon;

static NOINLINE void ed_run(char c, u8 n)
{
    memset(fbuf + eon, c, n);
    eon += n;
}
static NOINLINE void ed_flush(void)
{
    outn(1, fbuf, eon);
    eon = 0;
}
/* the cursor to column `to`: BS to go left, the text again to go right */
static NOINLINE void ed_go(u8 to)
{
    if (ed_pos > to) { ed_run('\b', (u8)(ed_pos - to)); ed_pos = to; ed_flush(); }
    if (ed_pos < to) { outn(1, line_buf + ed_pos, (u16)(to - ed_pos)); ed_pos = to; }
}
/* what changed: the text from column `from` (where the terminal's cursor is),
 * `blanks` spaces over what a delete left, then BS back to ed_pos */
static NOINLINE void ed_fix(u8 from, u8 blanks)
{
    outn(1, line_buf + from, (u16)(ed_len - from));
    ed_run(' ', blanks);
    /* A2-1927: ed_fix is the only two-run stager.  The BS count below is
     * `blanks` (ed_set), or `blanks` is 1 (ed_del) or 0 (insert) with the
     * count <= 254, so `blanks + count` can pass 255 only when blanks > 127:
     * exactly the Ctrl-U/history repaint of a line >128 chars that used to
     * wrap eon and run past fbuf[256].  Flush the spaces first then -- an
     * earlier, shorter write, the byte stream unchanged.  (The generic
     * `count > 255 - blanks` form costs +26..30 B and does not fit under
     * the 2 B this binary has under $BE00.) */
    if (blanks > 127)
        ed_flush();
    ed_run('\b', (u8)(ed_len + blanks - ed_pos));
    ed_flush();
}
/* the whole line is `a` now, the cursor at its end */
static NOINLINE void ed_set(const char *a)
{
    u8 old = ed_len, n = (u8)strlen(a);
    ed_go(0);
    memcpy(line_buf, a, n); line_buf[n] = 0; ed_len = ed_pos = n;
    ed_fix(0, old > n ? (u8)(old - n) : 0);
}

/* the next byte of a key sequence; 0 at the end of input (not a key: the next read of the line ends it) */
static NOINLINE char rd1(void)
{
    char c;
    return read(0, &c, 1) > 0 ? c : 0;
}

/* delete the character at the cursor: the tail moves up (the NUL too) */
static LC_CODE void ed_shift(void)
{
    u8 i;
    for (i = ed_pos; i < ed_len; ++i) line_buf[i] = line_buf[i + 1];
    --ed_len;
}

/* delete the character at the cursor: the tail moves up, a blank covers the last */
static LC_CODE void ed_del(void)
{
    ed_shift();
    ed_fix(ed_pos, 1);
}

/* A2-1921: Backspace used to be 3 one-byte writes at the end of the line and
 * 14 mid-line, each one a separate write(2) the PTY relay magnified into the
 * visible cursor dance on the 60 Hz CRT.  Delete the character before the
 * cursor and stage the whole repaint -- BS, the tail shifted up, one blank,
 * BS back to the cursor -- in fbuf, then emit it with one write(2): "\b \b"
 * (3 bytes) at the end of the line, tail+3 mid-line.  Only a tail longer than
 * 126 bytes, whose repaint cannot fit one 256-byte buffer, takes a second
 * write (the BS run alone). */
static LC_CODE void ed_bs(void)
{
    u8 q = (u8)(ed_pos - 1), tail = (u8)(ed_len - ed_pos);

    ed_pos = q;
    ed_shift();
    fbuf[0] = '\b';
    memcpy(fbuf + 1, line_buf + q, tail);
    fbuf[tail + 1] = ' ';
    eon = (u8)(tail + 2);
    if (eon > 128)
        ed_flush();
    ed_run('\b', (u8)(tail + 1));
    ed_flush();
}

static LC_CODE int read_line_ed(const char *pr)
{
    u8 hi = hcnt; char c;
    ed_len = ed_pos = 0; line_buf[0] = 0;
    outs(1, pr);
    if (tty_raw(1) < 0) return -1;
    for (;;) {
        if (read(0, &c, 1) <= 0) { tty_raw(0); return -1; }
        if (c == '\r' || c == '\n') { outn(1, "\n", 1); break; }
        if (c == 4 && !ed_len) { tty_raw(0); return -1; }
        if (c == 3) { outn(1, "^C\n", 3); ed_len = 0; line_buf[0] = 0; break; }
        if (c == '\t') {
            if (ed_pos == ed_len) tab_complete();
        } else if (c == 8 || c == 127) {
            if (ed_pos) ed_bs();
        } else if (c == 21) ed_set("");
        else if (c == 1) ed_go(0);
        else if (c == 5) ed_go(ed_len);
        else if (c == 27 || c == 11) {
            char s2 = 'A'; u8 t;
            if (c == 27) {              /* ESC [ params final, or ESC O final: the final decides */
                char s1; u8 p = 0;
                s1 = rd1();
                if (s1 != '[' && s1 != 'O') continue;
                while ((s2 = rd1()) >= '0' && s2 <= ';')        /* digits and ;: n is the key of ESC [ n ~ */
                    if (s2 <= '9') p = (u8)(p * 10 + (u8)(s2 - '0'));
                if (s2 == '~') s2 = p == 1 ? 'H' : p == 4 ? 'F' : p == 3 ? 'd' : 0;
            }
            if (s2 == 'A' && hi > 0) --hi;
            else if (s2 == 'B' && hi < hcnt) ++hi;
            else {
                if (s2 == 'C' && ed_pos < ed_len) t = (u8)(ed_pos + 1);
                else if (s2 == 'D' && ed_pos) t = (u8)(ed_pos - 1);
                else if (s2 == 'H') t = 0;
                else if (s2 == 'F') t = ed_len;
                else if (s2 == 'd' && ed_pos < ed_len) { ed_del(); continue; }
                else continue;
                ed_go(t);
                continue;
            }
            ed_set(hi < hcnt ? hist[hi] : "");
        } else if ((u8)c >= 32 && ed_len < MAX_LINE - 1) {
            u8 from = ed_pos, i;
            for (i = (u8)(ed_len + 1); i > from; --i) line_buf[i] = line_buf[i - 1];   /* the NUL too */
            line_buf[from] = c; ++ed_len; ++ed_pos; ed_fix(from, 0);
        }
    }
    tty_raw(0); line_buf[ed_len] = 0; return ed_len;
}

#ifdef MSH_TEST_MAIN
/* A2-1160 host regression hook: parse CMD's redirections, build the child
 * fdaction list exactly as the guest spawn does, and copy the records
 * (3 bytes each, no END) into BUF. OUT_FD >= 0 models a pipeline write
 * end. Returns the record count, or -1 on a parse or open failure. */
int msh_test_fdacts(const char *cmd, int out_fd, unsigned char *buf, int buflen)
{
    SCmd sc; char tmp[256]; u8 i, n;
    if (strlen(cmd) >= sizeof(tmp)) return -1;
    strcpy(tmp, cmd);
    if (parse_scmd(tmp, &sc) < 0) return -1;
    sp_ctx.in_fd = -1; sp_ctx.out_fd = (i8)out_fd; sp_ctx.c1 = -1;
    sp_ctx.rs = sc.redirs; sp_ctx.nr = sc.nr;
    if (build_fdacts() < 0) { free_scmd(&sc); return -1; }
    n = (u8)(fd_na / 3);
    for (i = 0; i < n; ++i) {
        if ((int)(i * 3) + 3 > buflen) break;
        buf[i * 3] = fd_acts[i * 3]; buf[i * 3 + 1] = fd_acts[i * 3 + 1]; buf[i * 3 + 2] = fd_acts[i * 3 + 2];
    }
    while (fd_nopen) close(fd_opens[--fd_nopen]);
    free_scmd(&sc);
    return (int)n;
}
#endif

int main(int argc, char **argv)
{
    int i = 1; char *src = 0, **ep;
#ifdef MSH_HOST
    signal(SIGPIPE, SIG_IGN);
#endif
    if (argc > 0 && argv[0]) arg0 = argv[0];
    if (environ) for (ep = environ; *ep; ++ep) { char *eq = strchr(*ep, '='); if (eq) vset_kv(*ep, (u16)(eq - *ep), 1); }
    if (!vget("PATH")) vset("PATH", "/bin", 1);
    if (!vget("PS1"))  vset("PS1", "msh$ ", 0);
    if (!vget("IFS"))  vset("IFS", " \t\n", 0);
#ifdef MSH_USE_LC
    if (argc > 0 && argv[0] && argv[0][0] == '/') self_path = argv[0];
#endif

    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (streq(argv[i], "-c") && i + 1 < argc) { src = xstrdup(argv[++i]); ++i; break; }
        if (streq(argv[i], "-e")) opt_e = 1;
        else if (streq(argv[i], "-i")) opt_i = 1;
        else if (streq(argv[i], "--")) { ++i; break; }
        ++i;
    }
    if (!src && i < argc) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) { err2(argv[i], ": cannot open"); return 127; }
        src = slurp_fd(fd); close(fd);
    }
    if (src) {
        if (i < argc) { arg0 = argv[i++]; pos_av = argv + i; pos_ac = argc - i; }
        eval_str_top(src); free(src);
    } else if (tty_raw(1) < 0) {
        src = slurp_fd(0); eval_str_top(src); free(src);
    } else {
        tty_raw(0); is_tty = 1;
        while (!exiting) {
            const char *pr = vget("PS1"); reap_jobs();
            if (read_line_ed(pr ? pr : "msh$ ") < 0) break;
            hist_add(line_buf); returning = 0; eval_str_top(line_buf);
        }
    }
    return exiting ? exit_code : last_rc;
}
