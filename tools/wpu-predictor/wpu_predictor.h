/* A2-1869 (GitHub #20 phase 2): fixed-memory C99 transition predictor and
 * demand-time ticket validator for the masked-feature WPU service-chain
 * model.  HOST / MODEL only: this is an offline predictor/validator model,
 * not a driver for real hardware, and it performs no I/O beyond trace files.
 *
 * The module is a faithful, static-allocation port of the A2-1864 Python
 * reference (`scripts/wpu-predictor-masked-replay.py`): the same observable
 * feature mask, online Markov table (orders 1..3), top-K rollout, role
 * abstraction, context-sensitive result identity, input-generation freshness
 * and identity/owner/generation validation.  The differential harness
 * (`scripts/test-a21869-parity.py`) proves bit-for-bit parity on the A2-1864
 * held-out families, the adversarial ticket classes and the projected
 * measured corpus.
 *
 * No dynamic allocation is used anywhere in this module.
 */
#ifndef WPU_PREDICTOR_H
#define WPU_PREDICTOR_H

#include <stddef.h>
#include <stdint.h>

#define WP_HISTORY 3
#define WP_QUEUE_DEPTH 8
/* A2-1890: the firmware target overrides these two so its static context
 * is sized for the capacity it actually inits (32) and for the 15-byte
 * a2tr symbol families; the host tools/gates keep the 64/40 defaults. */
#ifndef WP_MAX_CAPACITY
#define WP_MAX_CAPACITY 64
#endif
#define WP_MAX_SYMS 8
#ifndef WP_MAX_STR
#define WP_MAX_STR 384
#endif
#ifndef WP_STR_LEN
#define WP_STR_LEN 40
#endif
#define WP_MAX_STEPS 512
#define WP_MAX_WORKLOADS 16
#define WP_MAX_SERVED 64
#define WP_MAX_BIND 32
#define WP_LOOKAHEAD 6
#define WP_MAX_TOPK 4

/* Event visibility classes (a demand step is a marker for masking). */
typedef enum {
    WP_K_MARKER = 0,
    WP_K_BUS_READ = 1,
    WP_K_BUS_WRITE = 2,
    WP_K_SLOT_SUBMIT = 3,
    WP_K_FORBIDDEN = 15
} wp_kind;

typedef enum {
    WP_SVC_NONE = 0,
    WP_SVC_READ = 1,
    WP_SVC_COPY = 2,
    WP_SVC_CRC32 = 3,
    WP_SVC_SHA256 = 4
} wp_service;

#define WP_SVC_BIT(s) (1u << (unsigned)(s))
#define WP_SPEC_MASK_ALL \
    (WP_SVC_BIT(WP_SVC_CRC32) | WP_SVC_BIT(WP_SVC_SHA256) | \
     WP_SVC_BIT(WP_SVC_COPY))

typedef enum {
    WP_EV_NONE = 0,
    WP_EV_LRU = 1,
    WP_EV_DECAY = 2,
    WP_EV_PINNED_LRU = 3
} wp_eviction;

typedef enum {
    WP_ADM_REFUSE = 0,
    WP_ADM_REPLACE = 1
} wp_admission;

/*: A context whose best follower holds >= this share (q8) becomes pinned
 * (pinned-lru protects it from cold-miss churn).  Primed contexts are
 * pinned at birth; the flag is monotone. */
#define WP_PIN_Q8 205

/* ---- masked .a2tr passive-bus ingestion (A2-1873) ---------------------- */
#define WP_A2TR_HEADER 48
#define WP_A2TR_RECORD 8
#define WP_A2TR_WINDOW_BASE 0xC000u
#define WP_A2TR_WINDOW_LEN 0x100u
#define WP_A2TR_PIN_READ 0x01u   /* raw R/W pin: 1 = READ (A2-1827) */
#define WP_A2TR_SYNC 0x02u       /* opcode fetch -> masked */
#define WP_A2TR_IRQ 0x04u
#define WP_A2TR_RESET 0x08u
#define WP_A2TR_IOSEL 0x10u
#define WP_A2TR_DEVSEL 0x20u
#define WP_A2TR_MARKER 0x40u     /* host-synthesized -> masked */
#define WP_A2TR_RESERVED 0x80u   /* malformed: fail closed */
#define WP_A2TR_MASKED (WP_A2TR_SYNC | WP_A2TR_MARKER)
#define WP_A2TR_KNOWN (WP_A2TR_PIN_READ | WP_A2TR_SYNC | WP_A2TR_IRQ | \
                       WP_A2TR_RESET | WP_A2TR_IOSEL | WP_A2TR_DEVSEL | \
                       WP_A2TR_MARKER)

typedef enum {
    WP_ADV_NONE = 0,
    WP_ADV_WRONG_OWNER = 1,
    WP_ADV_WRONG_IDENTITY = 2,
    WP_ADV_STALE = 3,
    WP_ADV_ALL = 4
} wp_adversary;

/* Symbol namespace (as produced by the reference `_symbol`). */
typedef enum {
    WP_SYM_RUN = 0,
    WP_SYM_OPEN = 1,
    WP_SYM_CLOSE = 2,
    WP_SYM_GUEST = 3,
    WP_SYM_READ = 4,
    WP_SYM_WRITE = 5,
    WP_SYM_DEMAND = 6,
    WP_SYM_SUBMIT = 7
} wp_sym_kind;

typedef struct {
    uint8_t kind;      /* wp_sym_kind */
    uint8_t svc;       /* wp_service for demands/submits */
    int16_t content;   /* interned id (maybe a role marker) or -1 */
    int16_t context;   /* interned context id or -1 */
    int16_t size;      /* symbol size (demands/submits) or -1 */
} wp_sym;

typedef struct {
    wp_kind kind;      /* visibility class */
    uint8_t svc;       /* demand/submit service or WP_SVC_NONE */
    uint8_t sym_kind;  /* wp_sym_kind for markers */
    int16_t head;      /* interned head name or -1 */
    int16_t sym1;      /* interned second symbol element or -1 */
    int16_t content;   /* interned content id or -1 */
    int16_t context;   /* interned context id or -1 */
    int16_t stage;     /* stage index or -1 */
    int16_t role;      /* interned role id or -1 */
    int16_t size;      /* bytes */
    int is_demand;     /* svc != NONE */
    uint8_t proto;     /* .a2tr protocol step (descriptor/readback) */
    double cycles;     /* software-path cost */
} wp_step;

typedef struct {
    wp_step steps[WP_MAX_STEPS];
    int n;
    double measured;
} wp_workload;

typedef struct {
    wp_sym sym[WP_MAX_SYMS];
    uint16_t count[WP_MAX_SYMS];
    uint8_t n;
} wp_dist;

typedef struct {
    uint8_t used;
    uint8_t pinned;             /* protected from pinned-lru churn */
    int16_t scope;              /* interned scope id or -1 */
    uint8_t order;              /* 1..WP_HISTORY */
    wp_sym ctx[WP_HISTORY];     /* ctx[0] oldest; 0..order-1 valid */
    wp_dist dist;
    uint32_t last_used;
} wp_entry;

typedef struct {
    uint8_t svc;
    int16_t content;
    int16_t context;
    int16_t size;
} wp_key;

typedef struct {
    uint8_t svc;
    int16_t content;
    int16_t context;
    int16_t size;
} wp_cand;

typedef struct {
    wp_sym key;
    uint8_t svc;
    int16_t content;
    int16_t context;
    int16_t size;
    uint8_t owner;              /* 0 wpu0, 1 cogs0, 2 dma0, 3 rogue */
    int32_t generation;
    uint8_t has_start;
    double start;
    double end;
    uint8_t poisoned;
    uint8_t rejected;
} wp_spec;

typedef struct {
    /* configuration */
    int mode;                   /* 0 hints, 1 observation */
    int abstraction;            /* 0 concrete, 1 role */
    int topk;
    int theta_q8;
    unsigned spec_mask;
    int capacity;               /* 1..WP_MAX_CAPACITY */
    wp_eviction eviction;
    wp_admission admission;
    double cancel_cycles;
    wp_adversary adversary;
    int priming;                /* contexts learned here are pinned */
    long replaced;              /* queue admissions after cancellation */

    /* transition table (static; capacity <= WP_MAX_CAPACITY) */
    wp_entry tbl[WP_MAX_CAPACITY];
    int nentries;
    uint32_t tick;

    /* observable chain state */
    wp_sym hist[WP_HISTORY];
    int nhist;
    int16_t scope;

    /* role binding: role id -> most recent concrete content id */
    int16_t bind_role[WP_MAX_BIND];
    int16_t bind_content[WP_MAX_BIND];
    int nbind;

    /* demanded result keys in the current chain (cleared by RUN) */
    wp_key served[WP_MAX_SERVED];
    int nserved;

    /* speculation queue */
    wp_spec pending[WP_QUEUE_DEPTH];
    int npending;

    /* input generations and watched-window shadow */
    int32_t gen[WP_MAX_STR];
    uint8_t shadow[WP_MAX_STR];

    /* accounting */
    double t;
    double guest;
    double wasted;
    long demands, ready, hits, misses, late, specs, refused, mispredicts;
    long accepted, ref_identity, ref_owner, ref_generation;
} wp_state;

typedef struct {
    long specs, ready, accepted, misp, late, hits, refs[3], refused_queue;
    long replaced;
    int table_entries;
    double guest, net, wasted;
} wp_result;

/* Interned string pool (tool-side, separate from predictor state). */
typedef struct {
    char s[WP_MAX_STR][WP_STR_LEN];
    int n;
} wp_pool;

/* ---- names, interning, owners, masking -------------------------------- */
int wp_intern(wp_pool *p, const char *s);
const char *wp_svc_name(uint8_t svc);
int wp_svc_from_name(const char *s);
const char *wp_sym_kind_name(uint8_t k);
uint8_t wp_owner_of(uint8_t svc);
int16_t wp_role_marker(wp_pool *p, int16_t role);
int wp_feature_observable(wp_kind kind);

/* ---- workloads -------------------------------------------------------- */
int wp_build_heldout(wp_pool *p, const char *family, const char *split,
                     wp_workload *out);
int wp_parse_trace(wp_pool *p, const char *path, wp_workload *out);

/* ---- predictor / replay ----------------------------------------------- */
void wp_state_init(wp_state *st, int mode, int abstraction, int topk,
                   int theta_q8, unsigned spec_mask, int capacity,
                   wp_eviction eviction, wp_adversary adversary,
                   double cancel_cycles);
void wp_state_set_admission(wp_state *st, wp_admission admission);

/* ---- masked .a2tr passive-bus ingestion (A2-1873) --------------------- */
int wp_read_a2tr(wp_pool *p, const char *path, wp_workload *out,
                 long *masked, long *dropped, unsigned long long *digest);
void wp_note_write(wp_state *st, int16_t content);
int wp_validate_ticket(const wp_spec *spec, uint8_t svc, int16_t content,
                       int16_t context, int16_t size, int32_t generation,
                       uint8_t owner);
wp_sym wp_symbol_of(wp_pool *p, const wp_state *st, const wp_step *s);
int wp_observe(wp_pool *p, wp_state *st, const wp_step *s);
void wp_replay_step(wp_pool *p, wp_state *st, const wp_step *s);
void wp_run_workload(wp_pool *p, wp_state *st, const wp_workload *wl);
void wp_prime_step(wp_pool *p, wp_state *st, const wp_step *s);
void wp_flush_pending(wp_state *st);
void wp_prime(wp_pool *p, wp_state *st, const wp_workload *const *wls,
              int nwl);
double wp_baseline(const wp_workload *wl);

/* ---- studies ---------------------------------------------------------- */
int wp_run_parity(wp_pool *p, const char *dir);
void wp_print_footprint(void);
int wp_run_sweep(wp_pool *p, const char *tracedir);

/* ---- unit/fuzz test hooks --------------------------------------------- */
int wp_test_learn(wp_state *st, int order, const wp_sym *ctx,
                  const wp_sym *sym);
int wp_table_find(const wp_state *st, int order, const wp_sym *ctx,
                  const wp_sym *sym);
int wp_ranked_symbols(const wp_pool *p, const wp_state *st,
                      const wp_sym *hist, int nhist, int k, wp_sym *out);
int wp_select_victim(const wp_state *st);

#endif /* WPU_PREDICTOR_H */
