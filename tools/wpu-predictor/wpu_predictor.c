/* A2-1869 fixed-memory C99 predictor + demand-time validator.
 *
 * Faithful static-allocation port of the A2-1864 Python reference for the
 * masked-feature service-chain model.  See wpu_predictor.h for the contract
 * and docs/architecture/wpu-predictor-masked-replay.md for the model
 * provenance.  HOST / MODEL only; no dynamic allocation, no hardware I/O.
 */
#include "wpu_predictor.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* names, interning, owners, masking                                   */
/* ------------------------------------------------------------------ */

static const char *const WP_SVC_NAMES[] = {
    "-", "read", "copy", "crc32", "sha256"
};

/* symbol-kind names in wp_sym_kind order (RUN..SUBMIT) */
static const char *const WP_SYM_NAMES[] = {
    "RUN", "OPEN", "CLOSE", "GUEST", "READ", "WRITE", "DEMAND", "SUBMIT"
};

int wp_intern(wp_pool *p, const char *s)
{
    int i;
    if (s == NULL) {
        return -1;
    }
    for (i = 0; i < p->n; i++) {
        if (strcmp(p->s[i], s) == 0) {
            return i;
        }
    }
    if (p->n >= WP_MAX_STR) {
        return -1;
    }
    snprintf(p->s[p->n], WP_STR_LEN, "%s", s);
    return p->n++;
}

const char *wp_svc_name(uint8_t svc)
{
    if (svc > WP_SVC_SHA256) {
        return "-";
    }
    return WP_SVC_NAMES[svc];
}

int wp_svc_from_name(const char *s)
{
    int i;
    for (i = 0; i <= (int)WP_SVC_SHA256; i++) {
        if (strcmp(s, WP_SVC_NAMES[i]) == 0) {
            return i;
        }
    }
    return -1;
}

const char *wp_sym_kind_name(uint8_t k)
{
    if (k > WP_SYM_SUBMIT) {
        return "-";
    }
    return WP_SYM_NAMES[k];
}

uint8_t wp_owner_of(uint8_t svc)
{
    switch (svc) {
    case WP_SVC_SHA256:
        return 1; /* cogs0 */
    case WP_SVC_COPY:
        return 2; /* dma0 */
    default:
        return 0; /* wpu0 (crc32, read) */
    }
}

int16_t wp_role_marker(wp_pool *p, int16_t role)
{
    char buf[WP_STR_LEN];
    if (role < 0 || role >= p->n) {
        return -1;
    }
    snprintf(buf, sizeof(buf), "\x01%s", p->s[role]);
    return (int16_t)wp_intern(p, buf);
}

int wp_feature_observable(wp_kind kind)
{
    switch (kind) {
    case WP_K_MARKER:
    case WP_K_BUS_READ:
    case WP_K_BUS_WRITE:
    case WP_K_SLOT_SUBMIT:
        return 1;
    default:
        return 0; /* WP_K_FORBIDDEN and unknown kinds fail closed */
    }
}

/* ------------------------------------------------------------------ */
/* service cost model (guest 65C02 cycles; provenance in the doc)      */
/* ------------------------------------------------------------------ */

#define WP_SVC_TABLES(X) \
    X(READ, 200.0, 6.0, 2.06, 0.0, 0.0) \
    X(COPY, 131.0, 2.06, 0.0, 15.0, 177.0) \
    X(CRC32, 200.0, 6.0, 2.0, 20.0, 0.0) \
    X(SHA256, 100.0, 11.5, 4.0, 64.0, 0.0)

static double svc_const(uint8_t svc, int which)
{
    switch (svc) {
#define WP_ROW(name, setup, per_b, exec, sw_pb, sw_fx) \
    case WP_SVC_##name: { \
        static const double v[5] = {setup, per_b, exec, sw_pb, sw_fx}; \
        return which < 5 ? v[which] : 0.0; \
    }
    WP_SVC_TABLES(WP_ROW)
#undef WP_ROW
    default:
        return 0.0;
    }
}

static double wp_serve_cycles(uint8_t svc, int size)
{
    return svc_const(svc, 0) + svc_const(svc, 1) * (double)size;
}

static double wp_exec_cycles(uint8_t svc, int size)
{
    return svc_const(svc, 2) * (double)size;
}

static double wp_sw_cycles(uint8_t svc, int size)
{
    return svc_const(svc, 4) + svc_const(svc, 3) * (double)size;
}

static double wp_submit_cost(const wp_state *st)
{
    (void)st;
    return 50.0;
}

static double wp_readback_cost(const wp_state *st)
{
    (void)st;
    return 70.0;
}

static double wp_spec_submit_cost(const wp_state *st)
{
    (void)st;
    return 10.0;
}

static double wp_charge(wp_state *st, double c)
{
    st->guest += c;
    st->t += c;
    return c;
}

/* ------------------------------------------------------------------ */
/* symbols                                                             */
/* ------------------------------------------------------------------ */

static int sym_eq(const wp_sym *a, const wp_sym *b)
{
    return a->kind == b->kind && a->svc == b->svc &&
           a->content == b->content && a->context == b->context &&
           a->size == b->size;
}

static wp_sym sym_zero(void)
{
    wp_sym z;
    z.kind = WP_SYM_RUN;
    z.svc = WP_SVC_NONE;
    z.content = -1;
    z.context = -1;
    z.size = -1;
    return z;
}

static int16_t sym_content_of(wp_pool *p, const wp_state *st,
                              const wp_step *s)
{
    if (st->abstraction == 1 && s->role >= 0 && s->content >= 0) {
        return wp_role_marker(p, s->role);
    }
    return s->content;
}

wp_sym wp_symbol_of(wp_pool *p, const wp_state *st, const wp_step *s)
{
    wp_sym z = sym_zero();
    if (s->is_demand) {
        z.kind = WP_SYM_DEMAND;
        z.svc = s->svc;
        z.content = sym_content_of(p, st, s);
        z.context = s->context;
        z.size = s->size;
        return z;
    }
    if (s->kind == WP_K_SLOT_SUBMIT) {
        z.kind = WP_SYM_SUBMIT;
        z.svc = s->svc;
        z.content = sym_content_of(p, st, s);
        z.context = s->context;
        z.size = s->size;
        return z;
    }
    if (s->kind == WP_K_BUS_READ) {
        z.kind = WP_SYM_READ;
    } else if (s->kind == WP_K_BUS_WRITE) {
        z.kind = WP_SYM_WRITE;
    } else {
        z.kind = s->sym_kind;
    }
    if (st->abstraction == 1 && s->role >= 0 && s->content >= 0 &&
        z.kind != WP_SYM_RUN && z.kind != WP_SYM_GUEST) {
        z.content = wp_role_marker(p, s->role);
    } else {
        z.content = s->sym1 >= 0 ? s->sym1 : s->content;
    }
    return z;
}

/* Python-tuple ordering for symbols (used only to rank equal-count
 * candidates deterministically, exactly like the reference's
 * `sorted(dist.items(), key=lambda kv: (kv[1], kv[0]))`). */
typedef struct {
    int t;          /* 0 int, 1 pool string, 2 service name */
    long iv;
    int16_t id;
} wp_elem;

static int sym_elems(const wp_sym *s, wp_elem *e)
{
    int n = 0;
    if (s->kind == WP_SYM_DEMAND || s->kind == WP_SYM_SUBMIT) {
        e[n].t = 2; e[n].iv = s->svc; e[n].id = -1; n++;
        e[n].t = 1; e[n].iv = 0; e[n].id = s->content; n++;
        e[n].t = 0; e[n].iv = s->size; e[n].id = -1; n++;
        if (s->context >= 0) {
            e[n].t = 1; e[n].iv = 0; e[n].id = s->context; n++;
        }
    } else {
        e[n].t = 1; e[n].iv = 0; e[n].id = s->content; n++;
    }
    return n;
}

static int elem_cmp(const wp_elem *a, const wp_elem *b, const wp_pool *p)
{
    if (a->t == 0 && b->t == 0) {
        return a->iv < b->iv ? -1 : (a->iv > b->iv ? 1 : 0);
    }
    if (a->t != b->t) {
        return a->t < b->t ? -1 : 1; /* never happens in this grammar */
    }
    if (a->t == 1) {
        return strcmp(p->s[a->id], p->s[b->id]);
    }
    return strcmp(wp_svc_name((uint8_t)a->iv),
                  wp_svc_name((uint8_t)b->iv));
}

static int sym_cmp(const wp_pool *p, const wp_sym *a, const wp_sym *b)
{
    int i, na, nb, n, c;
    wp_elem ea[4], eb[4];
    c = strcmp(wp_sym_kind_name(a->kind), wp_sym_kind_name(b->kind));
    if (c != 0) {
        return c < 0 ? -1 : 1;
    }
    na = sym_elems(a, ea);
    nb = sym_elems(b, eb);
    n = na < nb ? na : nb;
    for (i = 0; i < n; i++) {
        c = elem_cmp(&ea[i], &eb[i], p);
        if (c != 0) {
            return c < 0 ? -1 : 1;
        }
    }
    if (na != nb) {
        return na < nb ? -1 : 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* transition table                                                    */
/* ------------------------------------------------------------------ */

static int dist_find(const wp_dist *d, const wp_sym *sym)
{
    int i;
    for (i = 0; i < d->n; i++) {
        if (sym_eq(&d->sym[i], sym)) {
            return i;
        }
    }
    return -1;
}

static int table_find_ctx(const wp_state *st, int order, const wp_sym *ctx)
{
    int i, j;
    for (i = 0; i < WP_MAX_CAPACITY; i++) {
        const wp_entry *e = &st->tbl[i];
        if (!e->used || e->scope != st->scope || e->order != order) {
            continue;
        }
        for (j = 0; j < order; j++) {
            if (!sym_eq(&e->ctx[j], &ctx[j])) {
                break;
            }
        }
        if (j == order) {
            return i;
        }
    }
    return -1;
}

int wp_table_find(const wp_state *st, int order, const wp_sym *ctx,
                  const wp_sym *sym)
{
    (void)sym;
    return table_find_ctx(st, order, ctx);
}

static long entry_total(const wp_entry *e)
{
    long t = 0;
    int i;
    for (i = 0; i < e->dist.n; i++) {
        t += e->dist.count[i];
    }
    return t;
}

int wp_select_victim(const wp_state *st)
{
    int i, best = -1;
    for (i = 0; i < WP_MAX_CAPACITY; i++) {
        if (!st->tbl[i].used) {
            continue;
        }
        if (best < 0) {
            best = i;
            continue;
        }
        if (st->eviction == WP_EV_DECAY) {
            long ta = entry_total(&st->tbl[i]);
            long tb = entry_total(&st->tbl[best]);
            if (ta < tb || (ta == tb &&
                            st->tbl[i].last_used < st->tbl[best].last_used)) {
                best = i;
            }
        } else if (st->tbl[i].last_used < st->tbl[best].last_used) {
            best = i;
        }
    }
    return best;
}

static void entry_decay(wp_entry *e)
{
    int i, w = 0;
    for (i = 0; i < e->dist.n; i++) {
        uint16_t c = (uint16_t)(e->dist.count[i] >> 1);
        if (c > 0) {
            e->dist.sym[w] = e->dist.sym[i];
            e->dist.count[w] = c;
            w++;
        }
    }
    e->dist.n = (uint8_t)w;
}

static int wp_evict(wp_state *st)
{
    int i, v;
    if (st->eviction == WP_EV_NONE) {
        return 0;
    }
    if (st->eviction == WP_EV_LRU) {
        v = wp_select_victim(st);
        if (v < 0) {
            return 0;
        }
        st->tbl[v].used = 0;
        st->nentries--;
        return 1;
    }
    for (i = 0; i < WP_MAX_CAPACITY; i++) {
        if (!st->tbl[i].used) {
            continue;
        }
        entry_decay(&st->tbl[i]);
        if (st->tbl[i].dist.n == 0) {
            st->tbl[i].used = 0;
            st->nentries--;
        }
    }
    if (st->nentries >= st->capacity) {
        v = wp_select_victim(st);
        if (v >= 0) {
            st->tbl[v].used = 0;
            st->nentries--;
        }
    }
    return st->nentries < st->capacity;
}

static int wp_table_add(wp_state *st, int order, const wp_sym *ctx,
                        const wp_sym *sym)
{
    int i, j, slot = -1;
    wp_entry *e;
    i = table_find_ctx(st, order, ctx);
    if (i >= 0) {
        wp_dist *d = &st->tbl[i].dist;
        j = dist_find(d, sym);
        if (j >= 0) {
            d->count[j]++;
        } else if (d->n < WP_MAX_SYMS) {
            d->sym[d->n] = *sym;
            d->count[d->n] = 1;
            d->n++;
        }
        st->tbl[i].last_used = ++st->tick;
        return 1;
    }
    if (st->nentries >= st->capacity && !wp_evict(st)) {
        return 0;
    }
    for (i = 0; i < WP_MAX_CAPACITY; i++) {
        if (!st->tbl[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return 0;
    }
    e = &st->tbl[slot];
    memset(e, 0, sizeof(*e));
    e->used = 1;
    e->scope = st->scope;
    e->order = (uint8_t)order;
    for (j = 0; j < order; j++) {
        e->ctx[j] = ctx[j];
    }
    e->dist.n = 1;
    e->dist.sym[0] = *sym;
    e->dist.count[0] = 1;
    e->last_used = ++st->tick;
    st->nentries++;
    return 1;
}

static int wp_pass_theta(const wp_state *st, long count, long total)
{
    if (total <= 0) {
        return 0;
    }
    return (long)((count * 256L) / total) >= (long)st->theta_q8;
}

int wp_ranked_symbols(const wp_pool *p, const wp_state *st,
                      const wp_sym *hist, int nhist, int k, wp_sym *out)
{
    int order;
    for (order = WP_HISTORY; order >= 1; order--) {
        int i, nout = 0, n;
        long total = 0;
        int idx[WP_MAX_SYMS];
        const wp_dist *d;
        int ei;
        if (nhist < order) {
            continue;
        }
        ei = table_find_ctx(st, order, hist + (nhist - order));
        if (ei < 0) {
            continue;
        }
        d = &st->tbl[ei].dist;
        n = d->n;
        if (n == 0) {
            continue;
        }
        for (i = 0; i < n; i++) {
            total += d->count[i];
            idx[i] = i;
        }
        for (i = 1; i < n; i++) {        /* insertion sort: (count, sym) */
            int key = idx[i];
            int j = i - 1;
            while (j >= 0 &&
                   (d->count[idx[j]] > d->count[key] ||
                    (d->count[idx[j]] == d->count[key] &&
                     sym_cmp(p, &d->sym[idx[j]], &d->sym[key]) > 0))) {
                idx[j + 1] = idx[j];
                j--;
            }
            idx[j + 1] = key;
        }
        for (i = n - 1; i >= 0 && nout < k; i--) {
            if (wp_pass_theta(st, d->count[idx[i]], total)) {
                out[nout++] = d->sym[idx[i]];
            }
        }
        if (nout > 0) {
            return nout;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* validation                                                          */
/* ------------------------------------------------------------------ */

int wp_validate_ticket(const wp_spec *spec, uint8_t svc, int16_t content,
                       int16_t context, int16_t size, int32_t generation,
                       uint8_t owner)
{
    if (spec->svc != svc || spec->content != content ||
        spec->context != context || spec->size != size) {
        return 0;
    }
    if (spec->owner != owner) {
        return 0;
    }
    if (spec->generation != generation) {
        return 0;
    }
    return 1;
}

static int refuse_reason(const wp_spec *spec, uint8_t svc, int16_t content,
                         int16_t context, int16_t size, int32_t generation,
                         uint8_t owner)
{
    if (spec->svc != svc || spec->content != content ||
        spec->context != context || spec->size != size) {
        return 0; /* identity */
    }
    if (spec->owner != owner) {
        return 1; /* owner */
    }
    if (spec->generation != generation) {
        return 2; /* generation */
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* predictor state and replay                                          */
/* ------------------------------------------------------------------ */

void wp_state_init(wp_state *st, int mode, int abstraction, int topk,
                   int theta_q8, unsigned spec_mask, int capacity,
                   wp_eviction eviction, wp_adversary adversary,
                   double cancel_cycles)
{
    memset(st, 0, sizeof(*st));
    st->mode = mode;
    st->abstraction = abstraction;
    st->topk = topk < 1 ? 1 : (topk > WP_MAX_TOPK ? WP_MAX_TOPK : topk);
    st->theta_q8 = theta_q8;
    st->spec_mask = spec_mask;
    st->capacity = capacity < 1 ? 1
                  : (capacity > WP_MAX_CAPACITY ? WP_MAX_CAPACITY : capacity);
    st->eviction = eviction;
    st->adversary = adversary;
    st->cancel_cycles = cancel_cycles;
    st->scope = -1;
    st->nbind = 0;
    st->nserved = 0;
}

void wp_note_write(wp_state *st, int16_t content)
{
    if (content >= 0 && content < WP_MAX_STR) {
        st->gen[content]++;
    }
}

static void bind_set(wp_state *st, int16_t role, int16_t content)
{
    int i;
    for (i = 0; i < st->nbind; i++) {
        if (st->bind_role[i] == role) {
            st->bind_content[i] = content;
            return;
        }
    }
    if (st->nbind < WP_MAX_BIND) {
        st->bind_role[st->nbind] = role;
        st->bind_content[st->nbind] = content;
        st->nbind++;
    }
}

static int16_t bind_get(const wp_state *st, int16_t role)
{
    int i;
    for (i = 0; i < st->nbind; i++) {
        if (st->bind_role[i] == role) {
            return st->bind_content[i];
        }
    }
    return -1;
}

static int16_t bind_content(wp_pool *p, const wp_state *st,
                            int16_t content)
{
    if (content >= 0 && content < p->n && p->s[content][0] == '\x01') {
        int16_t role = (int16_t)wp_intern(p, p->s[content] + 1);
        return bind_get(st, role);
    }
    return content;
}

static void wp_learn(wp_state *st, const wp_sym *sym)
{
    int order;
    for (order = 1; order <= WP_HISTORY && order <= st->nhist; order++) {
        wp_table_add(st, order, st->hist + (st->nhist - order), sym);
    }
}

static int key_in_served(const wp_state *st, const wp_key *k)
{
    int i;
    for (i = 0; i < st->nserved; i++) {
        if (st->served[i].svc == k->svc && st->served[i].content == k->content &&
            st->served[i].context == k->context && st->served[i].size == k->size) {
            return 1;
        }
    }
    return 0;
}

static void served_add(wp_state *st, const wp_key *k)
{
    if (st->nserved < WP_MAX_SERVED) {
        st->served[st->nserved++] = *k;
    }
}

static int key_in_pending(const wp_state *st, const wp_key *k)
{
    int i;
    for (i = 0; i < st->npending; i++) {
        if (st->pending[i].svc == k->svc &&
            st->pending[i].content == k->content &&
            st->pending[i].context == k->context &&
            st->pending[i].size == k->size) {
            return 1;
        }
    }
    return 0;
}

static void start_speculation(wp_spec *sp, double now, int32_t generation)
{
    if (!sp->has_start) {
        sp->has_start = 1;
        sp->start = now;
        sp->end = now + wp_exec_cycles(sp->svc, sp->size);
        if (!sp->poisoned) {
            sp->generation = generation;
        }
    }
}

static void begin_stream(wp_state *st, int16_t content)
{
    int i;
    for (i = 0; i < st->npending; i++) {
        wp_spec *sp = &st->pending[i];
        if (!sp->has_start && sp->content == content) {
            start_speculation(sp, st->t, st->gen[content]);
        }
    }
}

static void settle_pending(wp_state *st)
{
    int i;
    for (i = 0; i < st->npending; i++) {
        wp_spec *sp = &st->pending[i];
        if (!sp->has_start && st->shadow[sp->content]) {
            start_speculation(sp, st->t, st->gen[sp->content]);
        }
    }
}

static void wp_poison(wp_pool *p, wp_state *st, wp_spec *sp)
{
    if (st->adversary == WP_ADV_NONE) {
        return;
    }
    sp->poisoned = 1;
    if (st->adversary == WP_ADV_WRONG_OWNER ||
        st->adversary == WP_ADV_ALL) {
        sp->owner = 3;
    }
    if (st->adversary == WP_ADV_WRONG_IDENTITY) {
        char buf[WP_STR_LEN];
        snprintf(buf, sizeof(buf), "%s?", p->s[sp->content]);
        sp->content = (int16_t)wp_intern(p, buf);
    }
    if (st->adversary == WP_ADV_STALE || st->adversary == WP_ADV_ALL) {
        sp->generation = st->gen[sp->content] - 1;
    }
}

static void wp_new_speculation(wp_pool *p, wp_state *st, uint8_t svc,
                               int16_t content, int size, int16_t context,
                               const wp_step *trigger)
{
    wp_key k;
    wp_spec *sp;
    if (st->npending >= WP_QUEUE_DEPTH) {
        st->refused++;
        return;
    }
    k.svc = svc;
    k.content = content;
    k.context = context;
    k.size = (int16_t)size;
    if (key_in_pending(st, &k)) {
        return;
    }
    sp = &st->pending[st->npending++];
    memset(sp, 0, sizeof(*sp));
    sp->svc = svc;
    sp->content = content;
    sp->context = context;
    sp->size = (int16_t)size;
    sp->owner = wp_owner_of(svc);
    sp->generation = st->gen[content];
    wp_poison(p, st, sp);
    st->specs++;
    wp_charge(st, wp_spec_submit_cost(st));
    if (st->shadow[content] ||
        (trigger != NULL && trigger->is_demand &&
         trigger->svc == WP_SVC_READ && trigger->content == content)) {
        start_speculation(sp, st->t, st->gen[content]);
    }
}

static int as_demand(const wp_state *st, const wp_sym *sym, wp_cand *c)
{
    if ((sym->kind == WP_SYM_DEMAND || sym->kind == WP_SYM_SUBMIT) &&
        sym->svc >= WP_SVC_READ && sym->svc <= WP_SVC_SHA256 &&
        (st->spec_mask & WP_SVC_BIT(sym->svc)) && sym->size >= 0) {
        c->svc = sym->svc;
        c->content = sym->content;
        c->context = sym->context;
        c->size = sym->size;
        return 1;
    }
    return 0;
}

static int wp_predict_demands(const wp_pool *p, const wp_state *st,
                              wp_cand *out)
{
    wp_sym first[WP_MAX_TOPK];
    wp_sym h[WP_HISTORY];
    int nf, i, step, nout = 0, hn;
    nf = wp_ranked_symbols(p, st, st->hist, st->nhist, st->topk, first);
    for (i = 0; i < nf; i++) {
        wp_sym sym = first[i];
        hn = st->nhist < WP_HISTORY ? st->nhist : WP_HISTORY;
        memcpy(h, st->hist + (st->nhist - hn), sizeof(wp_sym) * (size_t)hn);
        for (step = 0; step < WP_LOOKAHEAD; step++) {
            wp_cand c;
            int dup = 0, j;
            if (as_demand(st, &sym, &c)) {
                for (j = 0; j < nout; j++) {
                    if (out[j].svc == c.svc && out[j].content == c.content &&
                        out[j].context == c.context && out[j].size == c.size) {
                        dup = 1;
                        break;
                    }
                }
                if (!dup) {
                    out[nout++] = c;
                    break;      /* a new candidate ends this rollout */
                }
                /* a duplicate keeps rolling, exactly like the reference */
            }
            if (hn == WP_HISTORY) {
                memmove(h, h + 1, sizeof(wp_sym) * (WP_HISTORY - 1));
                hn--;
            }
            h[hn++] = sym;
            {
                wp_sym nxt;
                if (!wp_ranked_symbols(p, st, h, hn, 1, &nxt)) {
                    break;
                }
                sym = nxt;
            }
        }
        if (nout >= st->topk) {
            break;
        }
    }
    return nout;
}

static void wp_speculate(wp_pool *p, wp_state *st, const wp_step *trigger)
{
    wp_cand cands[WP_MAX_TOPK];
    int nc, i;
    if (st->nhist == 0) {
        return;
    }
    nc = wp_predict_demands(p, st, cands);
    for (i = 0; i < nc; i++) {
        int16_t content;
        wp_key key;
        if (cands[i].size <= 0) {
            continue;
        }
        content = bind_content(p, st, cands[i].content);
        if (content < 0) {
            continue;
        }
        key.svc = cands[i].svc;
        key.content = content;
        key.context = cands[i].context;
        key.size = cands[i].size;
        if (key_in_served(st, &key) || key_in_pending(st, &key)) {
            continue;
        }
        wp_new_speculation(p, st, cands[i].svc, content, cands[i].size,
                           cands[i].context, trigger);
    }
}

int wp_observe(wp_pool *p, wp_state *st, const wp_step *s)
{
    wp_sym sym;
    if (!wp_feature_observable(s->kind)) {
        return 0; /* fail closed on CPU-only/unobservable features */
    }
    if (st->mode == 1 && s->kind == WP_K_MARKER) {
        return 1; /* transparent observation: no explicit hints */
    }
    if (s->role >= 0 && s->content >= 0) {
        bind_set(st, s->role, s->content);
    }
    sym = wp_symbol_of(p, st, s);
    if (sym.kind == WP_SYM_RUN) {
        st->nhist = 0;
        st->scope = sym.content;
        st->nserved = 0;
    }
    wp_learn(st, &sym);
    if (st->nhist == WP_HISTORY) {
        memmove(st->hist, st->hist + 1,
                sizeof(wp_sym) * (WP_HISTORY - 1));
        st->nhist--;
    }
    st->hist[st->nhist++] = sym;
    wp_speculate(p, st, s);
    return 1;
}

static void wp_refuse(wp_state *st, int reason)
{
    if (reason == 0) {
        st->ref_identity++;
    } else if (reason == 1) {
        st->ref_owner++;
    } else if (reason == 2) {
        st->ref_generation++;
    }
}

static void wp_handle(wp_pool *p, wp_state *st, const wp_step *step)
{
    uint8_t svc = step->svc;
    (void)p;
    int16_t content = step->content;
    int16_t context = step->context;
    int16_t size = step->size;
    double cpu = step->cycles;
    uint8_t owner = wp_owner_of(svc);
    int32_t generation = (content >= 0 && content < WP_MAX_STR)
                         ? st->gen[content] : 0;
    wp_key key;
    int i, mi = -1, pmi = -1;
    double paid = -1.0;
    double late_wait = -1.0;
    int paid_set = 0;

    st->demands++;
    key.svc = svc;
    key.content = content;
    key.context = context;
    key.size = size;
    served_add(st, &key);
    for (i = 0; i < st->npending; i++) {
        if (!st->pending[i].rejected && st->pending[i].svc == svc &&
            st->pending[i].content == content &&
            st->pending[i].context == context &&
            st->pending[i].size == size) {
            mi = i;
            break;
        }
    }
    if (mi >= 0) {
        wp_spec *sp = &st->pending[mi];
        if (wp_validate_ticket(sp, svc, content, context, size,
                               generation, owner)) {
            pmi = mi;
            if (sp->has_start && sp->end <= st->t + 1e-9) {
                paid = wp_readback_cost(st);
                paid_set = 1;
            }
        } else {
            int reason = refuse_reason(sp, svc, content, context, size,
                                       generation, owner);
            wp_refuse(st, reason);
            st->pending[mi] = st->pending[st->npending - 1];
            st->npending--;
            st->mispredicts++;
            st->wasted += wp_spec_submit_cost(st);
            if (st->cancel_cycles > 0.0) {
                wp_charge(st, st->cancel_cycles);
            }
        }
    }
    if (!paid_set && svc == WP_SVC_READ && st->shadow[content]) {
        double served = wp_serve_cycles(WP_SVC_READ, size);
        if (served < cpu) {
            paid = served;
            paid_set = 1;
        }
    }
    {
        /* Capture the matched ticket's wait before it is swap-removed; the
         * slot is reused by the swap so a later read would see the wrong
         * ticket (A2-1869 differential finding). */
        late_wait = (pmi >= 0 && st->pending[pmi].has_start)
                        ? st->pending[pmi].end - st->t
                        : -1.0;
        if (late_wait < 0.0) {
            late_wait = -1.0;
        }
    }
    if (pmi >= 0) {
        st->pending[pmi] = st->pending[st->npending - 1];
        st->npending--;
    }
    if (paid_set) {
        wp_charge(st, paid);
        st->ready++;
        st->hits++;
        if (pmi >= 0) {
            st->accepted++;
        }
        return;
    }
    {
        double best = cpu;
        int best_kind = 2; /* 2 software, 1 reactive, 0 late */
        if (svc == WP_SVC_CRC32 || svc == WP_SVC_SHA256 ||
            svc == WP_SVC_COPY) {
            double reactive = wp_submit_cost(st) +
                              wp_serve_cycles(svc, size) +
                              wp_exec_cycles(svc, size) +
                              wp_readback_cost(st);
            if (reactive < best || (reactive == best && 1 < best_kind)) {
                best = reactive;
                best_kind = 1;
            }
        }
        if (late_wait >= 0.0) {
            double late = late_wait + wp_readback_cost(st);
            if (late < best || (late == best && 0 < best_kind)) {
                best = late;
                best_kind = 0;
            }
        }
        if (best_kind == 0) {
            st->late++;
        }
        wp_charge(st, best);
        st->misses++;
    }
}

void wp_flush_pending(wp_state *st)
{
    int i;
    for (i = 0; i < st->npending; i++) {
        st->mispredicts++;
        st->wasted += wp_spec_submit_cost(st);
        if (st->cancel_cycles > 0.0) {
            wp_charge(st, st->cancel_cycles);
        }
    }
    st->npending = 0;
}

void wp_run_workload(wp_pool *p, wp_state *st, const wp_workload *wl)
{
    int i;
    for (i = 0; i < wl->n; i++) {
        const wp_step *s = &wl->steps[i];
        if (s->content >= 0 && s->kind == WP_K_BUS_WRITE) {
            wp_note_write(st, s->content);
        }
        wp_observe(p, st, s);
        if (s->svc == WP_SVC_READ) {
            begin_stream(st, s->content);
        }
        if (s->is_demand) {
            wp_handle(p, st, s);
        } else {
            wp_charge(st, s->cycles);
        }
        if (s->content >= 0 &&
            (s->kind == WP_K_BUS_READ || s->kind == WP_K_BUS_WRITE)) {
            st->shadow[s->content] = 1;
        }
        settle_pending(st);
    }
    wp_flush_pending(st);
}

void wp_prime(wp_pool *p, wp_state *st, const wp_workload *const *wls,
              int nwl)
{
    int w, i, order;
    for (w = 0; w < nwl; w++) {
        const wp_workload *wl = wls[w];
        for (i = 0; i < wl->n; i++) {
            const wp_step *s = &wl->steps[i];
            wp_sym sym;
            if (st->mode == 1 && s->kind == WP_K_MARKER) {
                continue;
            }
            if (!wp_feature_observable(s->kind)) {
                continue;
            }
            sym = wp_symbol_of(p, st, s);
            if (sym.kind == WP_SYM_RUN) {
                st->nhist = 0;
                st->scope = sym.content;
                st->nserved = 0;
            }
            for (order = 1; order <= WP_HISTORY && order <= st->nhist;
                 order++) {
                wp_table_add(st, order, st->hist + (st->nhist - order),
                             &sym);
            }
            if (st->nhist == WP_HISTORY) {
                memmove(st->hist, st->hist + 1,
                        sizeof(wp_sym) * (WP_HISTORY - 1));
                st->nhist--;
            }
            st->hist[st->nhist++] = sym;
        }
    }
    st->nhist = 0;
}

double wp_baseline(const wp_workload *wl)
{
    return wl->measured;
}

int wp_test_learn(wp_state *st, int order, const wp_sym *ctx,
                  const wp_sym *sym)
{
    return wp_table_add(st, order, ctx, sym);
}

/* ------------------------------------------------------------------ */
/* held-out workload families (mirror the A2-1864 reference)           */
/* ------------------------------------------------------------------ */

static wp_step *step_add(wp_workload *w)
{
    wp_step *s = &w->steps[w->n++];
    memset(s, 0, sizeof(*s));
    s->svc = WP_SVC_NONE;
    s->head = -1;
    s->sym1 = -1;
    s->content = -1;
    s->context = -1;
    s->stage = -1;
    s->role = -1;
    s->size = 0;
    return s;
}

static void add_marker2(wp_pool *p, wp_workload *w, const char *head,
                        const char *name, int16_t content, int16_t role)
{
    wp_step *s = step_add(w);
    s->kind = WP_K_MARKER;
    s->head = (int16_t)wp_intern(p, head);
    s->sym1 = (int16_t)wp_intern(p, name);
    if (strcmp(head, "RUN") == 0) {
        s->sym_kind = WP_SYM_RUN;
    } else if (strcmp(head, "OPEN") == 0) {
        s->sym_kind = WP_SYM_OPEN;
    } else if (strcmp(head, "CLOSE") == 0) {
        s->sym_kind = WP_SYM_CLOSE;
    } else {
        s->sym_kind = WP_SYM_GUEST;
    }
    s->content = content;
    s->role = role;
}

static void add_read(wp_pool *p, wp_workload *w, int16_t content, int size,
                     int16_t role)
{
    wp_step *s = step_add(w);
    (void)p;
    s->kind = WP_K_BUS_READ;
    s->svc = WP_SVC_READ;
    s->is_demand = 1;
    s->content = content;
    s->role = role;
    s->size = (int16_t)size;
    s->cycles = 250.0 + 35.0 * (double)size;
}

static void add_submit(wp_pool *p, wp_workload *w, uint8_t svc,
                       int16_t content, int size, int16_t role,
                       int16_t context, int16_t stage)
{
    wp_step *s = step_add(w);
    (void)p;
    s->kind = WP_K_SLOT_SUBMIT;
    s->svc = svc;
    s->content = content;
    s->role = role;
    s->size = (int16_t)size;
    s->context = context;
    s->stage = stage;
}

static void add_demand(wp_pool *p, wp_workload *w, uint8_t svc,
                       int16_t content, int size, int16_t role,
                       int16_t context, int16_t stage)
{
    wp_step *s = step_add(w);
    (void)p;
    s->kind = WP_K_MARKER;
    s->sym_kind = WP_SYM_DEMAND;
    s->svc = svc;
    s->is_demand = 1;
    s->content = content;
    s->role = role;
    s->size = (int16_t)size;
    s->context = context;
    s->stage = stage;
    s->cycles = wp_sw_cycles(svc, size);
}

static void add_write(wp_pool *p, wp_workload *w, int16_t content,
                      int16_t role)
{
    wp_step *s = step_add(w);
    (void)p;
    s->kind = WP_K_BUS_WRITE;
    s->content = content;
    s->sym1 = content;
    s->role = role;
}

static void finish_workload(wp_workload *w)
{
    int i;
    double m = 0.0;
    for (i = 0; i < w->n; i++) {
        m += w->steps[i].cycles;
    }
    w->measured = m;
}

static void build_http(wp_pool *p, wp_workload *w, const char *tag)
{
    static const char *const roles[2] = {"req-body", "resp-body"};
    int i;
    int16_t r_req = (int16_t)wp_intern(p, roles[0]);
    int16_t r_resp = (int16_t)wp_intern(p, roles[1]);
    int16_t ctx_etag = (int16_t)wp_intern(p, "http:etag");
    int16_t ctx_resp = (int16_t)wp_intern(p, "http:resp");
    add_marker2(p, w, "RUN", "http-get", -1, -1);
    for (i = 1; i <= 3; i++) {
        char body[WP_STR_LEN], resp[WP_STR_LEN];
        int16_t cbody, cresp;
        snprintf(body, sizeof(body), "%s-body-%d", tag, i);
        snprintf(resp, sizeof(resp), "%s-resp-%d", tag, i);
        cbody = (int16_t)wp_intern(p, body);
        cresp = (int16_t)wp_intern(p, resp);
        add_marker2(p, w, "OPEN", body, cbody, r_req);
        add_read(p, w, cbody, 1528, r_req);
        add_submit(p, w, WP_SVC_SHA256, cbody, 1528, r_req, ctx_etag, 1);
        add_demand(p, w, WP_SVC_SHA256, cbody, 1528, r_req, ctx_etag, 1);
        add_marker2(p, w, "CLOSE", body, cbody, r_req);
        add_marker2(p, w, "OPEN", resp, cresp, r_resp);
        add_write(p, w, cresp, r_resp);
        add_submit(p, w, WP_SVC_COPY, cresp, 512, r_resp, ctx_resp, 2);
        add_demand(p, w, WP_SVC_COPY, cresp, 512, r_resp, ctx_resp, 2);
        add_marker2(p, w, "CLOSE", resp, cresp, r_resp);
    }
}

static void build_vfs(wp_pool *p, wp_workload *w, const char *tag)
{
    static const char *const roles[3] = {
        "vfs-file-1", "vfs-file-2", "vfs-file-3"
    };
    static const int sizes[3] = {512, 4096, 1528};
    int16_t r_dir = (int16_t)wp_intern(p, "vfs-dir");
    int16_t ctx_crc = (int16_t)wp_intern(p, "vfs:crc");
    int16_t ctx_copy = (int16_t)wp_intern(p, "vfs:copy");
    char tree[WP_STR_LEN];
    int16_t ctree;
    int i;
    snprintf(tree, sizeof(tree), "%s-tree", tag);
    ctree = (int16_t)wp_intern(p, tree);
    add_marker2(p, w, "RUN", "vfs-walk", -1, -1);
    add_marker2(p, w, "OPEN", tree, ctree, r_dir);
    add_read(p, w, ctree, 512, r_dir);
    add_marker2(p, w, "CLOSE", tree, ctree, r_dir);
    for (i = 0; i < 3; i++) {
        char file[WP_STR_LEN];
        int16_t cfile, r;
        snprintf(file, sizeof(file), "%s-file-%d", tag, i + 1);
        cfile = (int16_t)wp_intern(p, file);
        r = (int16_t)wp_intern(p, roles[i]);
        add_marker2(p, w, "OPEN", file, cfile, r);
        add_read(p, w, cfile, sizes[i], r);
        add_submit(p, w, WP_SVC_CRC32, cfile, sizes[i], r, ctx_crc, 1);
        add_demand(p, w, WP_SVC_CRC32, cfile, sizes[i], r, ctx_crc, 1);
        add_submit(p, w, WP_SVC_COPY, cfile, sizes[i], r, ctx_copy, 2);
        add_demand(p, w, WP_SVC_COPY, cfile, sizes[i], r, ctx_copy, 2);
        add_marker2(p, w, "CLOSE", file, cfile, r);
    }
}

static void build_svc_mix(wp_pool *p, wp_workload *w, const char *tag,
                          const char *split)
{
    static const uint8_t train_svcs[3] = {
        WP_SVC_CRC32, WP_SVC_CRC32, WP_SVC_SHA256
    };
    static const uint8_t eval_svcs[3] = {
        WP_SVC_SHA256, WP_SVC_CRC32, WP_SVC_SHA256
    };
    const uint8_t *svcs = strcmp(split, "train") == 0 ? train_svcs
                                                      : eval_svcs;
    int16_t r_job = (int16_t)wp_intern(p, "mix-job");
    int16_t ctx = (int16_t)wp_intern(p, "mix:dig");
    int i;
    add_marker2(p, w, "RUN", "svc-mix", -1, -1);
    for (i = 0; i < 3; i++) {
        char job[WP_STR_LEN];
        int16_t cjob;
        snprintf(job, sizeof(job), "%s-mix-%d", tag, i + 1);
        cjob = (int16_t)wp_intern(p, job);
        add_marker2(p, w, "OPEN", job, cjob, r_job);
        add_read(p, w, cjob, 1024, r_job);
        add_submit(p, w, svcs[i], cjob, 1024, r_job, ctx, i + 1);
        add_demand(p, w, svcs[i], cjob, 1024, r_job, ctx, i + 1);
        add_marker2(p, w, "CLOSE", job, cjob, r_job);
    }
}

int wp_build_heldout(wp_pool *p, const char *family, const char *split,
                     wp_workload *out)
{
    memset(out, 0, sizeof(*out));
    if (strcmp(family, "http-get") == 0) {
        build_http(p, out, strcmp(split, "train") == 0 ? "T" : "E");
    } else if (strcmp(family, "vfs-walk") == 0) {
        build_vfs(p, out, strcmp(split, "train") == 0 ? "T" : "E");
    } else if (strcmp(family, "svc-mix") == 0) {
        build_svc_mix(p, out, strcmp(split, "train") == 0 ? "T" : "E", split);
    } else {
        return 0;
    }
    add_marker2(p, out, "GUEST", "held-out guest-only work", -1, -1);
    out->steps[out->n - 1].cycles = 250000.0;
    finish_workload(out);
    return 1;
}

/* ------------------------------------------------------------------ */
/* trace parser (projected measured corpus)                            */
/* ------------------------------------------------------------------ */

static int marker_kind_from_name(const char *name)
{
    if (strcmp(name, "RUN") == 0) return WP_SYM_RUN;
    if (strcmp(name, "OPEN") == 0) return WP_SYM_OPEN;
    if (strcmp(name, "CLOSE") == 0) return WP_SYM_CLOSE;
    if (strcmp(name, "GUEST") == 0) return WP_SYM_GUEST;
    return WP_SYM_DEMAND;
}

int wp_parse_trace(wp_pool *p, const char *path, wp_workload *out)
{
    FILE *f = fopen(path, "r");
    char line[512], wlname[WP_STR_LEN];
    int nsteps = 0, i;
    if (f == NULL) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    if (fgets(line, sizeof(line), f) == NULL) {
        fclose(f);
        return 0;
    }
    if (fgets(line, sizeof(line), f) == NULL ||
        sscanf(line, "WORKLOAD %39s %d", wlname, &nsteps) != 2) {
        fclose(f);
        return 0;
    }
    for (i = 0; i < nsteps && i < WP_MAX_STEPS; i++) {
        char kind[24], head[WP_STR_LEN], svc[WP_STR_LEN];
        char content[WP_STR_LEN], cyc[64], ctx[WP_STR_LEN];
        char stage[WP_STR_LEN], role[WP_STR_LEN];
        int size = 0, ns;
        wp_step *s;
        if (fgets(line, sizeof(line), f) == NULL) {
            break;
        }
        ns = sscanf(line, "%23s %39s %39s %39s %d %63s %39s %39s %39s",
                    kind, head, svc, content, &size, cyc, ctx, stage, role);
        if (ns != 9) {
            fclose(f);
            return 0;
        }
        s = step_add(out);
        if (strcmp(kind, "marker") == 0) {
            s->kind = WP_K_MARKER;
            s->sym_kind = (uint8_t)marker_kind_from_name(head);
        } else if (strcmp(kind, "bus_read") == 0) {
            s->kind = WP_K_BUS_READ;
        } else if (strcmp(kind, "bus_write") == 0) {
            s->kind = WP_K_BUS_WRITE;
        } else if (strcmp(kind, "slot_submit") == 0) {
            s->kind = WP_K_SLOT_SUBMIT;
        } else {
            fclose(f);
            return 0;
        }
        s->head = (int16_t)wp_intern(p, head);
        if (strcmp(svc, "-") != 0 && strcmp(svc, "_") != 0) {
            int v = wp_svc_from_name(svc);
            if (v < 0) {
                fclose(f);
                return 0;
            }
            s->svc = (uint8_t)v;
            /* A submit is an observable op write; every other step that
             * carries a service is a demand (mirrors step.is_demand). */
            s->is_demand = s->kind != WP_K_SLOT_SUBMIT;
        }
        if (strcmp(content, "-") != 0 && strcmp(content, "_") != 0) {
            s->content = (int16_t)wp_intern(p, content);
            s->sym1 = s->content;
        }
        s->size = (int16_t)size;
        s->cycles = strtod(cyc, NULL);
        if (strcmp(ctx, "-") != 0 && strcmp(ctx, "_") != 0) {
            s->context = (int16_t)wp_intern(p, ctx);
        }
        if (strcmp(stage, "-") != 0 && strcmp(stage, "_") != 0) {
            s->stage = (int16_t)atoi(stage);
        }
        if (strcmp(role, "-") != 0 && strcmp(role, "_") != 0) {
            s->role = (int16_t)wp_intern(p, role);
        }
        if (s->kind == WP_K_MARKER && s->head < 0) {
            fclose(f);
            return 0;
        }
    }
    fclose(f);
    out->n = i;
    finish_workload(out);
    return i == nsteps;
}

/* ------------------------------------------------------------------ */
/* result + parity runner                                              */
/* ------------------------------------------------------------------ */

static wp_result make_result(const wp_state *st, double baseline)
{
    wp_result r;
    r.specs = st->specs;
    r.ready = st->ready;
    r.accepted = st->accepted;
    r.misp = st->mispredicts;
    r.late = st->late;
    r.hits = st->hits;
    r.refs[0] = st->ref_identity;
    r.refs[1] = st->ref_owner;
    r.refs[2] = st->ref_generation;
    r.refused_queue = st->refused;
    r.table_entries = st->nentries;
    r.guest = st->guest;
    r.net = baseline - st->guest;
    r.wasted = st->wasted;
    return r;
}

static long long milli(double x)
{
    return (long long)floor(x * 1000.0 + 0.5);
}

static void print_result(const char *label, const wp_result *r)
{
    printf("%s specs=%ld ready=%ld accepted=%ld misp=%ld late=%ld hits=%ld "
           "ref_identity=%ld ref_owner=%ld ref_generation=%ld refused_queue=%ld "
           "table=%d guest_milli=%lld net_milli=%lld wasted_milli=%lld\n",
           label, r->specs, r->ready, r->accepted, r->misp, r->late,
           r->hits, r->refs[0], r->refs[1], r->refs[2], r->refused_queue,
           r->table_entries, milli(r->guest), milli(r->net),
           milli(r->wasted));
}

static void replay_all(wp_pool *p, wp_state *st, wp_workload *wls, int nwl,
                       int rounds, wp_workload *prime_wls, int nprime)
{
    int rnd, i;
    if (nprime > 0) {
        wp_workload *ptrs[WP_MAX_WORKLOADS];
        for (i = 0; i < nprime; i++) {
            ptrs[i] = &prime_wls[i];
        }
        wp_prime(p, st, (const wp_workload *const *)ptrs, nprime);
    }
    for (rnd = 0; rnd < rounds; rnd++) {
        for (i = 0; i < nwl; i++) {
            wp_run_workload(p, st, &wls[i]);
        }
    }
}

static double baseline_of(const wp_workload *wls, int nwl, int rounds)
{
    double m = 0.0;
    int i;
    for (i = 0; i < nwl; i++) {
        m += wls[i].measured;
    }
    return m * (double)rounds;
}

static char *next_token(char **cursor, char *out, size_t n)
{
    char *s = *cursor;
    size_t k = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') {
        s++;
    }
    if (*s == '\0') {
        *cursor = s;
        return NULL;
    }
    while (*s != '\0' && *s != ' ' && *s != '\t' && *s != '\n' &&
           *s != '\r') {
        if (k + 1 < n) {
            out[k++] = *s;
        }
        s++;
    }
    out[k] = '\0';
    *cursor = s;
    return out;
}

struct run_spec {
    char label[200];
    char kind[16];
    char family[24];
    char mode[16];
    char abst[16];
    char ev[16];
    char adv[16];
    int cap, k, tq, prime, cancel, rounds;
};

static int parse_run_line(char *line, struct run_spec *rs)
{
    char *cur = line;
    char tok[128];
    memset(rs, 0, sizeof(*rs));
    rs->cap = 64;
    rs->k = 1;
    rs->tq = 153;
    rs->prime = 1;
    rs->rounds = 1;
    snprintf(rs->kind, sizeof(rs->kind), "heldout");
    snprintf(rs->mode, sizeof(rs->mode), "hints");
    snprintf(rs->abst, sizeof(rs->abst), "role");
    snprintf(rs->ev, sizeof(rs->ev), "none");
    snprintf(rs->adv, sizeof(rs->adv), "none");
    snprintf(rs->family, sizeof(rs->family), "-");
    if (next_token(&cur, tok, sizeof(tok)) == NULL || strcmp(tok, "RUN") != 0) {
        return 0;
    }
    if (next_token(&cur, tok, sizeof(tok)) == NULL) {
        return 0;
    }
    snprintf(rs->label, sizeof(rs->label), "%s", tok);
    while (next_token(&cur, tok, sizeof(tok)) != NULL) {
        char *eq = strchr(tok, '=');
        const char *val;
        if (eq == NULL) {
            continue;
        }
        *eq = '\0';
        val = eq + 1;
        if (strcmp(tok, "kind") == 0) {
            snprintf(rs->kind, sizeof(rs->kind), "%s", val);
        } else if (strcmp(tok, "family") == 0) {
            snprintf(rs->family, sizeof(rs->family), "%s", val);
        } else if (strcmp(tok, "mode") == 0) {
            snprintf(rs->mode, sizeof(rs->mode), "%s", val);
        } else if (strcmp(tok, "abst") == 0) {
            snprintf(rs->abst, sizeof(rs->abst), "%s", val);
        } else if (strcmp(tok, "cap") == 0) {
            rs->cap = atoi(val);
        } else if (strcmp(tok, "ev") == 0) {
            snprintf(rs->ev, sizeof(rs->ev), "%s", val);
        } else if (strcmp(tok, "k") == 0) {
            rs->k = atoi(val);
        } else if (strcmp(tok, "tq") == 0) {
            rs->tq = atoi(val);
        } else if (strcmp(tok, "prime") == 0) {
            rs->prime = atoi(val);
        } else if (strcmp(tok, "adv") == 0) {
            snprintf(rs->adv, sizeof(rs->adv), "%s", val);
        } else if (strcmp(tok, "cancel") == 0) {
            rs->cancel = atoi(val);
        } else if (strcmp(tok, "rounds") == 0) {
            rs->rounds = atoi(val);
        }
    }
    return 1;
}

static int adv_from_name(const char *s)
{
    if (strcmp(s, "wrong_owner") == 0) return WP_ADV_WRONG_OWNER;
    if (strcmp(s, "wrong_identity") == 0) return WP_ADV_WRONG_IDENTITY;
    if (strcmp(s, "stale") == 0) return WP_ADV_STALE;
    if (strcmp(s, "all") == 0) return WP_ADV_ALL;
    return WP_ADV_NONE;
}

static int ev_from_name(const char *s)
{
    if (strcmp(s, "lru") == 0) return WP_EV_LRU;
    if (strcmp(s, "decay") == 0) return WP_EV_DECAY;
    return WP_EV_NONE;
}

static int name_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

static int load_traces(wp_pool *p, const char *tracedir, wp_workload *wls)
{
    DIR *d = opendir(tracedir);
    struct dirent *de;
    static char names[WP_MAX_WORKLOADS][300];
    int n = 0, i;
    if (d == NULL) {
        return 0;
    }
    while ((de = readdir(d)) != NULL) {
        size_t l = strlen(de->d_name);
        if (strncmp(de->d_name, "measured-", 9) != 0 || l < 6 ||
            strcmp(de->d_name + l - 6, ".trace") != 0) {
            continue;
        }
        if (n >= WP_MAX_WORKLOADS) {
            continue;
        }
        snprintf(names[n], sizeof(names[n]), "%s", de->d_name);
        n++;
    }
    closedir(d);
    qsort(names, (size_t)n, sizeof(names[0]), name_cmp);
    for (i = 0; i < n; i++) {
        char path[4096];
        snprintf(path, sizeof(path), "%.2000s/%.300s", tracedir, names[i]);
        if (!wp_parse_trace(p, path, &wls[i])) {
            return -1;
        }
    }
    return n;
}

int wp_run_parity(wp_pool *p, const char *dir)
{
    char path[2048];
    FILE *f;
    char line[1024];
    struct run_spec rs;
    int nrun = 0;
    snprintf(path, sizeof(path), "%s/runs.txt", dir);
    f = fopen(path, "r");
    if (f == NULL) {
        fprintf(stderr, "wpu_predictor: cannot open %s\n", path);
        return 2;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        wp_workload eval_wl, train_wl;
        wp_workload measured[WP_MAX_WORKLOADS];
        wp_state st;
        wp_result res;
        int nwl = 0, nprime = 0;
        wp_workload *wls = NULL;
        wp_workload *pwls = NULL;
        if (strncmp(line, "RUN ", 4) != 0) {
            continue;
        }
        if (!parse_run_line(line, &rs)) {
            fprintf(stderr, "wpu_predictor: bad run line\n");
            fclose(f);
            return 2;
        }
        if (strcmp(rs.kind, "measured") == 0) {
            char tdir[2048];
            snprintf(tdir, sizeof(tdir), "%.2030s/traces", dir);
            nwl = load_traces(p, tdir, measured);
            if (nwl <= 0) {
                fprintf(stderr, "wpu_predictor: no traces in %s\n", tdir);
                fclose(f);
                return 2;
            }
            wls = measured;
            if (rs.prime) {
                pwls = measured;
                nprime = nwl;
            }
        } else {
            if (!wp_build_heldout(p, rs.family, "eval", &eval_wl) ||
                !wp_build_heldout(p, rs.family, "train", &train_wl)) {
                fprintf(stderr, "wpu_predictor: unknown family %s\n",
                        rs.family);
                fclose(f);
                return 2;
            }
            wls = &eval_wl;
            nwl = 1;
            if (rs.prime) {
                pwls = &train_wl;
                nprime = 1;
            }
        }
        wp_state_init(&st, strcmp(rs.mode, "observation") == 0 ? 1 : 0,
                      strcmp(rs.abst, "concrete") == 0 ? 0 : 1, rs.k,
                      rs.tq, WP_SPEC_MASK_ALL, rs.cap, ev_from_name(rs.ev),
                      (wp_adversary)adv_from_name(rs.adv),
                      (double)rs.cancel);
        replay_all(p, &st, wls, nwl, rs.rounds, pwls, nprime);
        res = make_result(&st, baseline_of(wls, nwl, rs.rounds));
        print_result(rs.label, &res);
        nrun++;
    }
    fclose(f);
    return nrun > 0 ? 0 : 2;
}

/* ------------------------------------------------------------------ */
/* footprint and sweep                                                 */
/* ------------------------------------------------------------------ */

void wp_print_footprint(void)
{
    int caps[3] = {16, 32, 64};
    int i;
    printf("A2-1869 C99 fixed-memory predictor footprint (HOST MODEL; no "
           "pointers in predictor state)\n");
    printf("sizeof_wp_sym=%d\n", (int)sizeof(wp_sym));
    printf("sizeof_wp_key=%d\n", (int)sizeof(wp_key));
    printf("sizeof_wp_cand=%d\n", (int)sizeof(wp_cand));
    printf("sizeof_wp_dist=%d\n", (int)sizeof(wp_dist));
    printf("sizeof_wp_entry=%d\n", (int)sizeof(wp_entry));
    printf("sizeof_wp_spec=%d\n", (int)sizeof(wp_spec));
    printf("sizeof_wp_step=%d\n", (int)sizeof(wp_step));
    printf("sizeof_wp_state=%d\n", (int)sizeof(wp_state));
    printf("str_pool_bytes=%d\n", (int)(WP_MAX_STR * WP_STR_LEN));
    for (i = 0; i < 3; i++) {
        int cap = caps[i];
        int table_bytes = cap * (int)sizeof(wp_entry);
        int state_bytes = (int)sizeof(wp_state) -
                          (WP_MAX_CAPACITY - cap) * (int)sizeof(wp_entry);
        printf("capacity=%d table_bytes=%d state_bytes=%d\n", cap,
               table_bytes, state_bytes);
    }
}

static const char *ev_name(wp_eviction ev)
{
    switch (ev) {
    case WP_EV_LRU: return "lru";
    case WP_EV_DECAY: return "decay";
    default: return "none";
    }
}

int wp_run_sweep(wp_pool *p, const char *tracedir)
{
    static const char *const fams[3] = {"http-get", "vfs-walk", "svc-mix"};
    static const int caps[3] = {16, 32, 64};
    static const wp_eviction evs[3] = {WP_EV_NONE, WP_EV_LRU, WP_EV_DECAY};
    static const int topks[2] = {1, 4};
    static const int cancels[2] = {0, 6};
    wp_workload measured[WP_MAX_WORKLOADS];
    int nmeasured = 0;
    int fi, mi, ci, ei, ki, xi;
    char tdir[512];
    snprintf(tdir, sizeof(tdir), "%s", tracedir);
    nmeasured = load_traces(p, tdir, measured);
    if (nmeasured < 0) {
        nmeasured = 0;
    }
    printf("# A2-1869 RAM/eviction/contention sweep (HOST MODEL)\n");
    printf("# kind family mode abstraction cap eviction k cancel specs ready "
           "accepted misp refused net_milli table state_bytes\n");
    for (fi = 0; fi < 3; fi++) {
        for (mi = 0; mi < 2; mi++) {
            wp_workload eval_wl, train_wl;
            wp_state st;
            wp_result res;
            if (!wp_build_heldout(p, fams[fi], "eval", &eval_wl) ||
                !wp_build_heldout(p, fams[fi], "train", &train_wl)) {
                continue;
            }
            for (ci = 0; ci < 3; ci++) {
                for (ei = 0; ei < 3; ei++) {
                    for (ki = 0; ki < 2; ki++) {
                        for (xi = 0; xi < 2; xi++) {
                            int state_bytes = (int)sizeof(wp_state) -
                                (WP_MAX_CAPACITY - caps[ci]) *
                                (int)sizeof(wp_entry);
                            wp_state_init(&st, mi, 1, topks[ki], 153,
                                          WP_SPEC_MASK_ALL, caps[ci], evs[ei],
                                          WP_ADV_NONE, (double)cancels[xi]);
                            {
                                const wp_workload *pw[1];
                                pw[0] = &train_wl;
                                wp_prime(p, &st, pw, 1);
                            }
                            wp_run_workload(p, &st, &eval_wl);
                            res = make_result(&st, baseline_of(&eval_wl, 1, 1));
                            printf("heldout %s %s role %d %s %d %d %ld %ld "
                                   "%ld %ld %ld %lld %d %d\n",
                                   fams[fi], mi ? "observation" : "hints",
                                   caps[ci], ev_name(evs[ei]), topks[ki],
                                   cancels[xi], res.specs, res.ready,
                                   res.accepted, res.misp,
                                   res.refused_queue, milli(res.net),
                                   res.table_entries, state_bytes);
                        }
                    }
                }
            }
        }
    }
    for (mi = 0; mi < 2 && nmeasured > 0; mi++) {
        for (ki = 0; ki < 2; ki++) {
            for (xi = 0; xi < 2; xi++) {
                wp_state st;
                wp_result res;
                int i;
                const wp_workload *pw[WP_MAX_WORKLOADS];
                for (i = 0; i < nmeasured; i++) {
                    pw[i] = &measured[i];
                }
                wp_state_init(&st, mi, 0, topks[ki], 77, WP_SPEC_MASK_ALL, 64,
                              WP_EV_LRU, WP_ADV_NONE, (double)cancels[xi]);
                wp_prime(p, &st, pw, nmeasured);
                for (i = 0; i < nmeasured; i++) {
                    wp_run_workload(p, &st, &measured[i]);
                }
                res = make_result(&st, baseline_of(measured, nmeasured, 1));
                printf("measured projected %s concrete 64 lru %d %d %ld %ld "
                       "%ld %ld %ld %lld %d %d\n",
                       mi ? "observation" : "hints", topks[ki], cancels[xi],
                       res.specs, res.ready, res.accepted, res.misp,
                       res.refused_queue, milli(res.net), res.table_entries,
                       (int)sizeof(wp_state));
            }
        }
    }
    return 0;
}
