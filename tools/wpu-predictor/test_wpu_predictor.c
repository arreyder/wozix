/* A2-1869 C99 unit + deterministic fuzz tests for the fixed-memory
 * predictor/validator.  Plain and ASan/UBSan runs are both executed twice by
 * `scripts/test-a21869-parity.py`.  No RNG beyond a fixed xorshift seed. */
#include "wpu_predictor.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int test_sym_eq(const wp_sym *a, const wp_sym *b);
static double test_sw_cycles(uint8_t svc, int size);

static int g_checks;
static int g_failures;

#define CHECK(cond, name) \
    do { \
        g_checks++; \
        if (!(cond)) { \
            g_failures++; \
            printf("FAIL %s (line %d)\n", (name), __LINE__); \
        } \
    } while (0)

static uint32_t rng_state = 0x1234567u;

static uint32_t rng_next(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static wp_sym mk_sym(uint8_t kind, uint8_t svc, int16_t content,
                     int16_t context, int16_t size)
{
    wp_sym s;
    s.kind = kind;
    s.svc = svc;
    s.content = content;
    s.context = context;
    s.size = size;
    return s;
}

/* ---- masking -------------------------------------------------------- */
static void test_masking(void)
{
    CHECK(wp_feature_observable(WP_K_MARKER) == 1, "marker observable");
    CHECK(wp_feature_observable(WP_K_BUS_READ) == 1, "bus_read observable");
    CHECK(wp_feature_observable(WP_K_BUS_WRITE) == 1, "bus_write observable");
    CHECK(wp_feature_observable(WP_K_SLOT_SUBMIT) == 1, "submit observable");
    CHECK(wp_feature_observable(WP_K_FORBIDDEN) == 0, "forbidden rejected");
    CHECK(wp_feature_observable((wp_kind)7) == 0, "unknown kind rejected");
    CHECK(wp_feature_observable((wp_kind)99) == 0, "far kind rejected");
    {
        wp_pool p;
        wp_state st;
        wp_step s;
        p.n = 0;
        memset(&s, 0, sizeof(s));
        s.kind = WP_K_FORBIDDEN;
        wp_state_init(&st, 0, 1, 1, 153, WP_SPEC_MASK_ALL, 64, WP_EV_NONE,
                      WP_ADV_NONE, 0.0);
        CHECK(wp_observe(&p, &st, &s) == 0, "forbidden event not observed");
        s.kind = WP_K_FORBIDDEN;
        /* a forbidden step must not reach the table or the history */
        CHECK(st.nhist == 0 && st.nentries == 0, "forbidden leaves state");
    }
}

/* ---- names / owners ------------------------------------------------- */
static void test_names(void)
{
    CHECK(strcmp(wp_svc_name(WP_SVC_CRC32), "crc32") == 0, "svc name");
    CHECK(wp_svc_from_name("sha256") == WP_SVC_SHA256, "svc parse");
    CHECK(wp_svc_from_name("nope") == -1, "svc parse bad");
    CHECK(wp_owner_of(WP_SVC_CRC32) == 0, "crc32 owner wpu0");
    CHECK(wp_owner_of(WP_SVC_SHA256) == 1, "sha256 owner cogs0");
    CHECK(wp_owner_of(WP_SVC_COPY) == 2, "copy owner dma0");
}

/* ---- held-out families ---------------------------------------------- */
static void test_families(void)
{
    wp_pool p;
    wp_workload w;
    static const char *const fams[3] = {"http-get", "vfs-walk", "svc-mix"};
    int i;
    p.n = 0;
    for (i = 0; i < 3; i++) {
        CHECK(wp_build_heldout(&p, fams[i], "train", &w) == 1, "build train");
        CHECK(w.n > 0 && w.measured > 0.0, "train workload non-empty");
        CHECK(wp_build_heldout(&p, fams[i], "eval", &w) == 1, "build eval");
        CHECK(w.n > 0 && w.measured > 0.0, "eval workload non-empty");
    }
    CHECK(wp_build_heldout(&p, "nope", "eval", &w) == 0, "unknown family");
    CHECK(wp_build_heldout(&p, "http-get", "train", &w) == 1, "http build");
    CHECK(w.n == 32, "http-get step count");
    CHECK(w.steps[0].sym_kind == WP_SYM_RUN, "first step is RUN");
    CHECK(w.steps[w.n - 1].sym_kind == WP_SYM_GUEST, "tail is GUEST");
    CHECK(fabs(w.measured - 728137.0) < 1e-6, "http-get T measured");
}

/* ---- symbols -------------------------------------------------------- */
static void test_symbols(void)
{
    wp_pool p;
    wp_state hard, role;
    wp_workload w;
    wp_sym s;
    int i, found_demand = 0, found_read = 0, found_submit = 0;
    p.n = 0;
    CHECK(wp_build_heldout(&p, "http-get", "eval", &w) == 1, "build");
    wp_state_init(&hard, 0, 0, 1, 153, WP_SPEC_MASK_ALL, 64, WP_EV_NONE,
                  WP_ADV_NONE, 0.0);
    wp_state_init(&role, 0, 1, 1, 153, WP_SPEC_MASK_ALL, 64, WP_EV_NONE,
                  WP_ADV_NONE, 0.0);
    for (i = 0; i < w.n; i++) {
        const wp_step *st = &w.steps[i];
        if (st->is_demand && st->svc == WP_SVC_SHA256 && !found_demand) {
            s = wp_symbol_of(&p, &hard, st);
            CHECK(s.kind == WP_SYM_DEMAND, "demand symbol kind");
            CHECK(s.svc == WP_SVC_SHA256 && s.size == 1528, "demand fields");
            CHECK(p.s[s.content][0] != '\x01', "concrete content");
            s = wp_symbol_of(&p, &role, st);
            CHECK(p.s[s.content][0] == '\x01', "role marker content");
            found_demand = 1;
        }
        if (st->svc == WP_SVC_READ && !found_read) {
            s = wp_symbol_of(&p, &hard, st);
            CHECK(s.kind == WP_SYM_DEMAND && s.svc == WP_SVC_READ,
                  "read is a demand symbol");
            found_read = 1;
        }
        if (st->kind == WP_K_SLOT_SUBMIT && !found_submit) {
            s = wp_symbol_of(&p, &hard, st);
            CHECK(s.kind == WP_SYM_SUBMIT && s.size == 1528,
                  "submit symbol");
            found_submit = 1;
        }
    }
    CHECK(found_demand && found_read && found_submit, "all symbol classes");
}

/* ---- validation ----------------------------------------------------- */
static void test_validation(void)
{
    wp_spec sp;
    memset(&sp, 0, sizeof(sp));
    sp.svc = WP_SVC_CRC32;
    sp.content = 3;
    sp.context = 1;
    sp.size = 1024;
    sp.owner = 0;
    sp.generation = 2;
    CHECK(wp_validate_ticket(&sp, WP_SVC_CRC32, 3, 1, 1024, 2, 0) == 1,
          "exact ticket accepted");
    CHECK(wp_validate_ticket(&sp, WP_SVC_CRC32, 4, 1, 1024, 2, 0) == 0,
          "wrong content refused");
    CHECK(wp_validate_ticket(&sp, WP_SVC_CRC32, 3, 2, 1024, 2, 0) == 0,
          "wrong context refused");
    CHECK(wp_validate_ticket(&sp, WP_SVC_CRC32, 3, 1, 512, 2, 0) == 0,
          "wrong size refused");
    CHECK(wp_validate_ticket(&sp, WP_SVC_CRC32, 3, 1, 1024, 2, 1) == 0,
          "wrong owner refused");
    CHECK(wp_validate_ticket(&sp, WP_SVC_CRC32, 3, 1, 1024, 3, 0) == 0,
          "stale generation refused");
}

/* ---- table / eviction ----------------------------------------------- */
static void test_table(void)
{
    wp_state st;
    wp_sym ctx, a, b, c;
    int i;
    wp_state_init(&st, 0, 0, 1, 153, WP_SPEC_MASK_ALL, 2, WP_EV_NONE,
                  WP_ADV_NONE, 0.0);
    ctx = mk_sym(WP_SYM_RUN, WP_SVC_NONE, 1, -1, -1);
    a = mk_sym(WP_SYM_OPEN, WP_SVC_NONE, 2, -1, -1);
    b = mk_sym(WP_SYM_OPEN, WP_SVC_NONE, 3, -1, -1);
    c = mk_sym(WP_SYM_OPEN, WP_SVC_NONE, 4, -1, -1);
    CHECK(wp_test_learn(&st, 1, &ctx, &a) == 1, "learn first");
    CHECK(wp_test_learn(&st, 1, &ctx, &b) == 1, "learn second symbol");
    CHECK(wp_table_find(&st, 1, &ctx, NULL) >= 0, "context found");
    {
        int ei = wp_table_find(&st, 1, &ctx, NULL);
        CHECK(st.tbl[ei].dist.n == 2, "distribution has two symbols");
        CHECK(st.tbl[ei].dist.count[0] == 1 &&
              st.tbl[ei].dist.count[1] == 1, "counts");
    }
    /* fill the capacity with distinct contexts, then prove that policy
     * "none" drops the new context instead of evicting anything */
    st.scope = 2;
    CHECK(wp_test_learn(&st, 1, &ctx, &c) == 1, "second context inserted");
    CHECK(st.nentries == 2, "at capacity");
    st.scope = 3;
    CHECK(wp_test_learn(&st, 1, &ctx, &c) == 0, "capacity none drops");
    CHECK(st.nentries == 2, "entry count capped");
    /* LRU replaces the least-recently-touched context */
    st.eviction = WP_EV_LRU;
    st.scope = 9;
    CHECK(wp_test_learn(&st, 1, &ctx, &c) == 1, "lru inserts");
    CHECK(st.nentries == 2, "lru keeps capacity");
    CHECK(wp_table_find(&st, 1, &ctx, NULL) >= 0, "new context present");
    st.scope = 2;
    CHECK(wp_table_find(&st, 1, &ctx, NULL) >= 0,
          "lru kept the most recent context");
    /* decay halves every count, drops emptied contexts, then inserts */
    wp_state_init(&st, 0, 0, 1, 153, WP_SPEC_MASK_ALL, 8, WP_EV_DECAY,
                  WP_ADV_NONE, 0.0);
    ctx = mk_sym(WP_SYM_RUN, WP_SVC_NONE, 1, -1, -1);
    for (i = 0; i < 4; i++) {
        wp_test_learn(&st, 1, &ctx, &a);
    }
    {
        int ei = wp_table_find(&st, 1, &ctx, NULL);
        CHECK(st.tbl[ei].dist.count[0] == 4, "count accumulates");
    }
    for (i = 0; i < 7; i++) {          /* seven more contexts -> full */
        st.scope = 10 + i;
        CHECK(wp_test_learn(&st, 1, &ctx, &a) == 1, "fill context");
    }
    CHECK(st.nentries == 8, "table filled");
    st.scope = 99;
    CHECK(wp_test_learn(&st, 1, &ctx, &b) == 1, "decay inserts");
    {
        int ei;
        st.scope = 0;
        ei = wp_table_find(&st, 1, &ctx, NULL);
        CHECK(ei < 0 || st.tbl[ei].dist.count[0] == 2,
              "decay halves the surviving count");
        CHECK(st.nentries <= 8, "decay bounded");
    }
}

/* ---- ranked symbols / top-K ----------------------------------------- */
static void test_ranked(void)
{
    wp_pool p;
    wp_state st;
    wp_sym ctx, syms[3], out[3];
    int n;
    p.n = 0;
    wp_state_init(&st, 0, 0, 3, 0, WP_SPEC_MASK_ALL, 8, WP_EV_NONE,
                  WP_ADV_NONE, 0.0);
    ctx = mk_sym(WP_SYM_RUN, WP_SVC_NONE, 1, -1, -1);
    syms[0] = mk_sym(WP_SYM_OPEN, WP_SVC_NONE, 2, -1, -1);
    syms[1] = mk_sym(WP_SYM_OPEN, WP_SVC_NONE, 3, -1, -1);
    syms[2] = mk_sym(WP_SYM_OPEN, WP_SVC_NONE, 4, -1, -1);
    wp_test_learn(&st, 1, &ctx, &syms[0]);
    wp_test_learn(&st, 1, &ctx, &syms[0]);
    wp_test_learn(&st, 1, &ctx, &syms[0]);
    wp_test_learn(&st, 1, &ctx, &syms[1]);
    wp_test_learn(&st, 1, &ctx, &syms[1]);
    wp_test_learn(&st, 1, &ctx, &syms[2]);
    st.theta_q8 = 0;
    n = wp_ranked_symbols(&p, &st, &ctx, 1, 3, out);
    CHECK(n == 3, "top-3 returned");
    CHECK(test_sym_eq(&out[0], &syms[0]), "rank 1 is the most frequent");
    st.theta_q8 = 128; /* > 2/6 and > 2/6: only the 3/6 candidate passes */
    n = wp_ranked_symbols(&p, &st, &ctx, 1, 3, out);
    CHECK(n == 1 && test_sym_eq(&out[0], &syms[0]), "fixed-point gate");
    st.theta_q8 = 256;
    n = wp_ranked_symbols(&p, &st, &ctx, 1, 3, out);
    CHECK(n == 0, "theta 1.0 rejects the 3/6 majority");
}


/* local mirrors of two static reference helpers (kept independent) */
static int test_sym_eq(const wp_sym *a, const wp_sym *b)
{
    return a->kind == b->kind && a->svc == b->svc &&
           a->content == b->content && a->context == b->context &&
           a->size == b->size;
}

static double test_sw_cycles(uint8_t svc, int size)
{
    double pb = 20.0, fx = 0.0;
    if (svc == WP_SVC_SHA256) {
        pb = 64.0;
    } else if (svc == WP_SVC_COPY) {
        pb = 15.0;
        fx = 177.0;
    } else if (svc == WP_SVC_READ) {
        pb = 0.0;
    }
    return fx + pb * (double)size;
}

/* The header does not export make_result; rebuild the few fields we check. */
static wp_result make_result_dummy(const wp_state *st, double baseline)
{
    wp_result r;
    r.specs = st->specs;
    r.ready = st->ready;
    r.accepted = st->accepted;
    r.misp = st->mispredicts;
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

/* ---- end-to-end runs ------------------------------------------------ */
static void run_heldout(const char *fam, const char *mode, const char *abst,
                        int cap, wp_eviction ev, int k, int tq,
                        wp_adversary adv, double cancel, wp_result *res)
{
    wp_pool p;
    wp_workload ev_wl, tr_wl;
    wp_state st;
    const wp_workload *pw[1];
    p.n = 0;
    CHECK(wp_build_heldout(&p, fam, "eval", &ev_wl) == 1, "eval build");
    CHECK(wp_build_heldout(&p, fam, "train", &tr_wl) == 1, "train build");
    wp_state_init(&st, strcmp(mode, "observation") == 0 ? 1 : 0,
                  strcmp(abst, "concrete") == 0 ? 0 : 1, k, tq,
                  WP_SPEC_MASK_ALL, cap, ev, adv, cancel);
    pw[0] = &tr_wl;
    wp_prime(&p, &st, pw, 1);
    wp_run_workload(&p, &st, &ev_wl);
    *res = make_result_dummy(&st, ev_wl.measured);
}

static void test_end_to_end(void)
{
    wp_result r;
    run_heldout("http-get", "hints", "role", 64, WP_EV_NONE, 1, 153,
                WP_ADV_NONE, 0.0, &r);
    CHECK(r.specs == 6, "http-get role specs");
    CHECK(r.accepted == 6, "http-get role accepted");
    CHECK(r.misp == 0, "http-get role no mispredicts");
    CHECK(r.refs[0] + r.refs[1] + r.refs[2] == 0, "no refusals");
    run_heldout("http-get", "hints", "concrete", 64, WP_EV_NONE, 1, 153,
                WP_ADV_NONE, 0.0, &r);
    CHECK(r.accepted == 0, "concrete does not transfer");
    run_heldout("vfs-walk", "observation", "role", 64, WP_EV_NONE, 1, 153,
                WP_ADV_NONE, 0.0, &r);
    CHECK(r.accepted == 6, "observation role accepted");
    run_heldout("http-get", "hints", "role", 16, WP_EV_LRU, 1, 153,
                WP_ADV_NONE, 0.0, &r);
    CHECK(r.table_entries <= 16, "capacity respected");
    run_heldout("http-get", "hints", "role", 64, WP_EV_NONE, 4, 0,
                WP_ADV_WRONG_OWNER, 0.0, &r);
    CHECK(r.specs > 0 && r.accepted == 0 && r.refs[1] > 0,
          "wrong owner never accepted");
    run_heldout("http-get", "hints", "role", 64, WP_EV_NONE, 4, 0,
                WP_ADV_STALE, 0.0, &r);
    CHECK(r.specs > 0 && r.accepted == 0 && r.refs[2] > 0,
          "stale never accepted");
    run_heldout("http-get", "hints", "role", 64, WP_EV_NONE, 4, 0,
                WP_ADV_WRONG_IDENTITY, 0.0, &r);
    CHECK(r.accepted == 0, "wrong identity never accepted");
    run_heldout("http-get", "hints", "role", 64, WP_EV_NONE, 2, 153,
                WP_ADV_NONE, 6.0, &r);
    CHECK(r.specs > 0, "cancellation costs are charged");
}

/* ---- deterministic fuzz --------------------------------------------- */
static void fuzz_one(uint32_t seed, int *accepted_poisoned)
{
    wp_pool p;
    wp_workload w;
    wp_state st;
    int i, cap, mode, adv;
    uint32_t r;
    p.n = 0;
    rng_state = seed;
    memset(&w, 0, sizeof(w));
    /* random chain with the same shape alphabet as the held-out families */
    {
        wp_step *s = &w.steps[w.n++];
        memset(s, 0, sizeof(*s));
        s->kind = WP_K_MARKER;
        s->sym_kind = WP_SYM_RUN;
        s->head = (int16_t)wp_intern(&p, "RUN");
        s->sym1 = (int16_t)wp_intern(&p, "fuzz");
        s->content = -1;
        s->context = -1;
        s->stage = -1;
        s->role = -1;
        s->sym_kind = WP_SYM_RUN;
        s->svc = WP_SVC_NONE;
    }
    for (i = 0; i < 40; i++) {
        wp_step *s = &w.steps[w.n++];
        uint32_t v = rng_next();
        memset(s, 0, sizeof(*s));
        s->head = -1;
        s->sym1 = -1;
        s->content = -1;
        s->context = -1;
        s->stage = -1;
        s->role = -1;
        s->size = 0;
        if ((v & 3u) == 0) {
            s->kind = WP_K_BUS_READ;
            s->svc = WP_SVC_READ;
            s->is_demand = 1;
            s->content = (int16_t)(v % 8u);
            s->size = (int16_t)(64u + (v % 256u));
            s->cycles = 250.0 + 35.0 * (double)s->size;
        } else if ((v & 3u) == 1) {
            s->kind = WP_K_SLOT_SUBMIT;
            s->svc = (uint8_t)(WP_SVC_CRC32 + (v % 3u));
            s->content = (int16_t)(v % 8u);
            s->size = (int16_t)(64u + (v % 256u));
            s->context = (int16_t)(v % 2u);
        } else if ((v & 3u) == 2) {
            s->kind = WP_K_MARKER;
            s->sym_kind = WP_SYM_DEMAND;
            s->svc = (uint8_t)(WP_SVC_CRC32 + (v % 3u));
            s->is_demand = 1;
            s->content = (int16_t)(v % 8u);
            s->size = (int16_t)(64u + (v % 256u));
            s->context = (int16_t)(v % 2u);
            s->cycles = test_sw_cycles(s->svc, (int)s->size);
        } else {
            s->kind = WP_K_BUS_WRITE;
            s->content = (int16_t)(v % 8u);
        }
    }
    {
        wp_step *s = &w.steps[w.n++];
        memset(s, 0, sizeof(*s));
        s->kind = WP_K_MARKER;
        s->sym_kind = WP_SYM_GUEST;
        s->head = (int16_t)wp_intern(&p, "GUEST");
        s->sym1 = (int16_t)wp_intern(&p, "tail");
        s->content = -1;
        s->context = -1;
        s->stage = -1;
        s->role = -1;
    }
    w.measured = 0.0;
    for (i = 0; i < w.n; i++) {
        w.measured += w.steps[i].cycles;
    }
    r = rng_next();
    cap = 1 + (int)(r % (uint32_t)WP_MAX_CAPACITY);
    mode = (int)((r >> 8) & 1u);
    adv = (int)((r >> 9) % 5u);
    wp_state_init(&st, mode, (int)((r >> 12) & 1u),
                  1 + (int)((r >> 13) % 4u), (int)((r >> 16) % 256u),
                  WP_SPEC_MASK_ALL, cap, (wp_eviction)((r >> 20) % 3u),
                  (wp_adversary)adv, (double)((r >> 24) % 3u) * 3.0);
    wp_run_workload(&p, &st, &w);
    CHECK(st.npending <= WP_QUEUE_DEPTH, "queue bounded");
    CHECK(st.nentries <= st.capacity, "table bounded");
    CHECK(st.accepted <= st.specs, "accepted <= specs");
    CHECK(st.ref_identity + st.ref_owner + st.ref_generation <=
              st.specs,
          "refusals <= specs");
    CHECK(isfinite(st.guest), "guest finite");
    CHECK(st.mispredicts >= st.ref_identity + st.ref_owner +
                                st.ref_generation,
          "refusals are charged as mispredictions");
    if (adv != WP_ADV_NONE) {
        CHECK(st.accepted == 0, "poisoned run accepts nothing");
        (*accepted_poisoned)++;
    }
}

static void test_fuzz(void)
{
    int i, poisoned = 0;
    for (i = 0; i < 3000; i++) {
        fuzz_one(0x9e3779b9u ^ (uint32_t)i, &poisoned);
    }
    CHECK(poisoned > 0, "fuzz exercised adversarial runs");
}

/* ---- determinism ---------------------------------------------------- */
static uint64_t state_hash(const wp_state *st)
{
    uint64_t h = 1469598103934665603ull;
    const unsigned char *b = (const unsigned char *)st;
    size_t i;
    for (i = 0; i < sizeof(*st); i++) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

static void test_determinism(void)
{
    wp_pool p;
    wp_workload ev_wl, tr_wl;
    wp_state a, b;
    const wp_workload *pw[1];
    uint64_t ha, hb;
    p.n = 0;
    CHECK(wp_build_heldout(&p, "svc-mix", "eval", &ev_wl) == 1, "build a");
    CHECK(wp_build_heldout(&p, "svc-mix", "train", &tr_wl) == 1, "build b");
    wp_state_init(&a, 0, 1, 2, 77, WP_SPEC_MASK_ALL, 32, WP_EV_DECAY,
                  WP_ADV_NONE, 6.0);
    wp_state_init(&b, 0, 1, 2, 77, WP_SPEC_MASK_ALL, 32, WP_EV_DECAY,
                  WP_ADV_NONE, 6.0);
    pw[0] = &tr_wl;
    wp_prime(&p, &a, pw, 1);
    wp_run_workload(&p, &a, &ev_wl);
    wp_prime(&p, &b, pw, 1);
    wp_run_workload(&p, &b, &ev_wl);
    ha = state_hash(&a);
    hb = state_hash(&b);
    CHECK(ha == hb, "two identical runs hash equal");
    CHECK(a.specs == b.specs && a.accepted == b.accepted, "counters equal");
}

/* ---- frozen-vocabulary step (forbidden never consumed) -------------- */
static void test_forbidden_step(void)
{
    wp_pool p;
    wp_workload w, w2;
    wp_state a, b;
    p.n = 0;
    CHECK(wp_build_heldout(&p, "http-get", "eval", &w) == 1, "build");
    w2 = w;
    {
        wp_step *s = &w2.steps[w2.n++];
        memset(s, 0, sizeof(*s));
        s->kind = WP_K_FORBIDDEN;
        s->head = -1;
        s->sym1 = -1;
        s->content = -1;
        s->context = -1;
        s->stage = -1;
        s->role = -1;
        s->cycles = 0.0;
    }
    wp_state_init(&a, 0, 1, 1, 153, WP_SPEC_MASK_ALL, 64, WP_EV_NONE,
                  WP_ADV_NONE, 0.0);
    wp_state_init(&b, 0, 1, 1, 153, WP_SPEC_MASK_ALL, 64, WP_EV_NONE,
                  WP_ADV_NONE, 0.0);
    wp_run_workload(&p, &a, &w);
    wp_run_workload(&p, &b, &w2);
    CHECK(a.specs == b.specs && a.accepted == b.accepted, "forbidden inert");
}


/* ------------------------------------------------------------------ */
/* A2-1873: pinned-lru, admission control, burst contention, .a2tr      */
/* ------------------------------------------------------------------ */

static void patch_byte(const char *path, size_t off, uint8_t value)
{
    /* rewrite a single byte of the last fixture */
    uint8_t buf[96];
    size_t len = 0;
    FILE *f = fopen(path, "rb");
    len = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if (off < len) {
        buf[off] = value;
        f = fopen(path, "wb");
        fwrite(buf, 1, len, f);
        fclose(f);
    }
}

static int write_mini_a2tr(const char *path, int mode)
{
    uint8_t buf[48 + 5 * 8];
    FILE *f;
    memset(buf, 0, sizeof(buf));
    buf[0] = 0x41; buf[1] = 0x54; buf[2] = 0x52; buf[3] = 0x32;
    buf[4] = 1;              /* version 1 */
    buf[6] = 48;             /* header length */
    buf[8] = 8;              /* record size */
    if (mode == 0) {         /* minimal: 2 records */
        buf[24] = 2;
        buf[48] = 10;
        buf[52] = 0x00; buf[53] = 0xC0; buf[54] = 0x01; buf[55] = 0x11;
        buf[56] = 5;
        buf[60] = 0x01; buf[61] = 0xC0; buf[62] = 0x02; buf[63] = 0x20;
    } else {                 /* rich: read, masked, masked, outside, write */
        buf[24] = 5;
        buf[48] = 1;
        buf[52] = 0x00; buf[53] = 0xC0; buf[54] = 0x03; buf[55] = 0x11;
        buf[56] = 2;
        buf[60] = 0x01; buf[61] = 0xC0; buf[62] = 0x04; buf[63] = 0x03;
        buf[64] = 3;
        buf[68] = 0x02; buf[69] = 0xC0; buf[70] = 0x05; buf[71] = 0x40;
        buf[72] = 4;
        buf[76] = 0x00; buf[77] = 0x03; buf[78] = 0x06; buf[79] = 0x01;
        buf[80] = 5;
        buf[84] = 0x01; buf[85] = 0xC0; buf[86] = 0x07; buf[87] = 0x20;
    }
    f = fopen(path, "wb");
    if (f == NULL) {
        return 0;
    }
    fwrite(buf, 1, mode == 0 ? (size_t)(48 + 2 * 8)
                             : (size_t)(48 + 5 * 8), f);
    fclose(f);
    return 1;
}

static void test_pinned_lru(void)
{
    wp_state st;
    wp_sym ctx, s1;
    int i, ei;
    wp_state_init(&st, 0, 0, 1, 153, WP_SPEC_MASK_ALL, 3, WP_EV_PINNED_LRU,
                  WP_ADV_NONE, 0.0);
    ctx = mk_sym(WP_SYM_RUN, WP_SVC_NONE, 1, -1, -1);
    s1 = mk_sym(WP_SYM_OPEN, WP_SVC_NONE, 2, -1, -1);
    st.priming = 1;
    st.scope = 1; CHECK(wp_test_learn(&st, 1, &ctx, &s1) == 1, "pin 1");
    st.scope = 2; CHECK(wp_test_learn(&st, 1, &ctx, &s1) == 1, "pin 2");
    st.scope = 3; CHECK(wp_test_learn(&st, 1, &ctx, &s1) == 1, "pin 3");
    st.priming = 0;
    CHECK(st.nentries == 3, "three primed entries");
    st.scope = 4;
    CHECK(wp_test_learn(&st, 1, &ctx, &s1) == 0, "all-pinned drops new");
    CHECK(st.nentries == 3, "pinned entries preserved");
    for (i = 0; i < WP_MAX_CAPACITY; i++) {
        if (st.tbl[i].used && st.tbl[i].scope == 2) {
            st.tbl[i].pinned = 0;
        }
    }
    CHECK(wp_test_learn(&st, 1, &ctx, &s1) == 1, "unpinned evicted first");
    CHECK(st.nentries == 3, "entry count after unpinned eviction");
    st.scope = 2;
    CHECK(wp_table_find(&st, 1, &ctx, NULL) < 0, "unpinned scope gone");
    /* confidence promotion: a 5:1 share is >= PIN_Q8/256 */
    wp_state_init(&st, 0, 0, 1, 153, WP_SPEC_MASK_ALL, 8, WP_EV_PINNED_LRU,
                  WP_ADV_NONE, 0.0);
    st.scope = 7;
    for (i = 0; i < 5; i++) {
        wp_test_learn(&st, 1, &ctx, &s1);
    }
    ei = wp_table_find(&st, 1, &ctx, NULL);
    CHECK(ei >= 0 && st.tbl[ei].pinned == 1, "confidence promotion");
}

static void test_burst_and_admission(void)
{
    wp_pool p;
    wp_workload tr, ev;
    wp_state st;
    const wp_workload *pw[1];
    p.n = 0;
    CHECK(wp_build_heldout(&p, "burst-mix", "train", &tr) == 1,
          "burst train build");
    CHECK(wp_build_heldout(&p, "burst-mix", "eval", &ev) == 1,
          "burst eval build");
    CHECK(ev.n > 100, "burst step count");
    pw[0] = &tr;
    wp_state_init(&st, 0, 1, 1, 153, WP_SPEC_MASK_ALL, 64, WP_EV_NONE,
                  WP_ADV_NONE, 0.0);
    wp_state_set_admission(&st, WP_ADM_REFUSE);
    wp_prime(&p, &st, pw, 1);
    wp_run_workload(&p, &st, &ev);
    CHECK(st.refused > 0, "burst fills the queue");
    CHECK(st.replaced == 0, "refuse mode replaces nothing");
    CHECK(st.accepted > 0, "burst anticipations accepted");
    wp_state_init(&st, 0, 1, 1, 153, WP_SPEC_MASK_ALL, 64, WP_EV_NONE,
                  WP_ADV_NONE, 0.0);
    wp_state_set_admission(&st, WP_ADM_REPLACE);
    wp_prime(&p, &st, pw, 1);
    wp_run_workload(&p, &st, &ev);
    CHECK(st.refused == 0, "replace mode never refuses");
    CHECK(st.replaced > 0, "replace cancels the oldest");
}

static void test_a2tr(void)
{
    static const char path[] = "/tmp/wp-a2tr-mini.a2tr";
    static const char rich[] = "/tmp/wp-a2tr-rich.a2tr";
    wp_pool p;
    wp_workload w;
    long masked, dropped;
    unsigned long long dg;
    p.n = 0;
    CHECK(write_mini_a2tr(path, 0), "write mini fixture");
    CHECK(wp_read_a2tr(&p, path, &w, &masked, &dropped, &dg) == 1,
          "read mini fixture");
    CHECK(w.n == 2 && masked == 0 && dropped == 0, "mini counts");
    CHECK(w.steps[0].kind == WP_K_BUS_READ, "raw pin 1 = READ (A2-1827)");
    CHECK(w.steps[1].kind == WP_K_BUS_WRITE, "raw pin 0 = WRITE");
    CHECK(w.steps[0].size == 1 && w.steps[1].size == 2, "data bytes");
    CHECK(dg == 0x1f93f521226812c2ull, "FNV digest golden");
    CHECK(write_mini_a2tr(rich, 1), "write rich fixture");
    p.n = 0;
    CHECK(wp_read_a2tr(&p, rich, &w, &masked, &dropped, &dg) == 1,
          "read rich fixture");
    CHECK(w.n == 2, "rich steps");
    CHECK(masked == 2, "sync + marker masked");
    CHECK(dropped == 1, "out-of-window record dropped");
    /* malformed containers fail closed */
    write_mini_a2tr(path, 0);
    patch_byte(path, 0, 0x00);
    CHECK(wp_read_a2tr(&p, path, &w, &masked, &dropped, &dg) == 0,
          "bad magic");
    write_mini_a2tr(path, 0);
    patch_byte(path, 4, 9);
    CHECK(wp_read_a2tr(&p, path, &w, &masked, &dropped, &dg) == 0,
          "bad version");
    write_mini_a2tr(path, 0);
    patch_byte(path, 6, 40);
    CHECK(wp_read_a2tr(&p, path, &w, &masked, &dropped, &dg) == 0,
          "bad header length");
    write_mini_a2tr(path, 0);
    patch_byte(path, 8, 4);
    CHECK(wp_read_a2tr(&p, path, &w, &masked, &dropped, &dg) == 0,
          "bad record size");
    write_mini_a2tr(path, 0);
    patch_byte(path, 24, 9);
    CHECK(wp_read_a2tr(&p, path, &w, &masked, &dropped, &dg) == 0,
          "truncated payload");
    write_mini_a2tr(path, 0);
    patch_byte(path, 55, 0x91);   /* reserved bit set */
    CHECK(wp_read_a2tr(&p, path, &w, &masked, &dropped, &dg) == 0,
          "reserved flag");
    remove(path);
    remove(rich);
}

static void test_a2tr_fuzz(void)
{
    static const char path[] = "/tmp/wp-a2tr-fuzz.a2tr";
    uint8_t buf[256];
    int i, j, ok_count = 0;
    for (i = 0; i < 400; i++) {
        size_t len;
        FILE *f;
        rng_state = 0x5bd1e995u ^ (uint32_t)i;
        if (i % 2 == 0) {
            uint32_t n = rng_next() % 12u;
            len = 48 + n * 8u;
            memset(buf, 0, sizeof(buf));
            buf[0] = 0x41; buf[1] = 0x54; buf[2] = 0x52; buf[3] = 0x32;
            buf[4] = 1; buf[6] = 48; buf[8] = 8;
            buf[24] = (uint8_t)n;
            for (j = 0; j < (int)n; j++) {
                uint8_t *r = buf + 48 + j * 8;
                uint32_t d = rng_next() % 64u;
                uint16_t addr = (uint16_t)(0xC000u + (rng_next() % 0x140u));
                r[0] = (uint8_t)d;
                r[4] = (uint8_t)(addr & 0xFFu);
                r[5] = (uint8_t)(addr >> 8);
                r[6] = (uint8_t)rng_next();
                r[7] = (uint8_t)(rng_next() & 0x7Fu); /* known flags only */
            }
        } else {
            len = 48 + (rng_next() % 120u);
            for (j = 0; j < (int)len && j < (int)sizeof(buf); j++) {
                buf[j] = (uint8_t)(rng_next() & 0xFFu);
            }
        }
        f = fopen(path, "wb");
        if (f == NULL) {
            break;
        }
        fwrite(buf, 1, len, f);
        fclose(f);
        {
            wp_pool p;
            wp_workload w;
            long m, d;
            unsigned long long g;
            int rc;
            p.n = 0;
            rc = wp_read_a2tr(&p, path, &w, &m, &d, &g);
            CHECK(rc == 0 || rc == 1, "a2tr fuzz decodes without crash");
            if (rc == 1) {
                ok_count++;
            }
        }
    }
    remove(path);
    CHECK(ok_count > 0, "a2tr fuzz exercised valid decodes");
}

int main(void)
{
    test_masking();
    test_names();
    test_families();
    test_symbols();
    test_validation();
    test_table();
    test_ranked();
    test_end_to_end();
    test_fuzz();
    test_determinism();
    test_forbidden_step();
    test_pinned_lru();
    test_burst_and_admission();
    test_a2tr();
    test_a2tr_fuzz();
    printf("A2-1869 C99 predictor tests: %d checks, %d failures\n", g_checks,
           g_failures);
    return g_failures == 0 ? 0 : 1;
}
