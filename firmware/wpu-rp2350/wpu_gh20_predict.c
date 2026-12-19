/* A2-1879: GH20 predictor port implementation (see wpu_gh20_predict.h).
 * Flag-gated: with -DWPU_GH20_PREDICT=0 this is an empty translation
 * unit, so it can be added unconditionally to firmware source lists. */
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT

#include "wpu_gh20_predict.h"

/* Local formatter (keeps the port freestanding-clean: no stdio). */
static void gh20_put_str(char *d, size_t cap, size_t *o, const char *s)
{
    while (*s != '\0' && *o + 1 < cap) {
        d[(*o)++] = *s++;
    }
    d[*o] = '\0';
}

static void gh20_put_hex4(char *d, size_t cap, size_t *o, uint16_t v)
{
    static const char hexd[] = "0123456789ABCDEF";
    if (*o + 4 < cap) {
        d[(*o)++] = hexd[(v >> 12) & 0xF];
        d[(*o)++] = hexd[(v >> 8) & 0xF];
        d[(*o)++] = hexd[(v >> 4) & 0xF];
        d[(*o)++] = hexd[v & 0xF];
        d[*o] = '\0';
    }
}

static uint8_t gh20_svc(uint8_t op)
{
    switch (op) {
    case WPU_GH20_OP_CRC32: return WP_SVC_CRC32;
    case WPU_GH20_OP_SHA256: return WP_SVC_SHA256;
    case WPU_GH20_OP_COPY: return WP_SVC_COPY;
    default: return WP_SVC_NONE;
    }
}

static void gh20_role(char *buf, size_t cap, uint16_t addr)
{
    size_t o = 0;
    gh20_put_str(buf, cap, &o, "a2tr-addr:");
    gh20_put_hex4(buf, cap, &o, addr);
}

static void gh20_content(char *buf, size_t cap, uint16_t hash)
{
    size_t o = 0;
    gh20_put_str(buf, cap, &o, "a2tr-op:");
    gh20_put_hex4(buf, cap, &o, hash);
}

static void gh20_bus_content(char *buf, size_t cap, uint16_t addr)
{
    size_t o = 0;
    gh20_put_str(buf, cap, &o, "a2tr:");
    gh20_put_hex4(buf, cap, &o, addr);
}

static void gh20_zero(void *d, size_t n)
{
    unsigned char *b = (unsigned char *)d;
    size_t i;
    for (i = 0; i < n; i++) {
        b[i] = 0;
    }
}

static void gh20_step_zero(wp_step *s)
{
    gh20_zero(s, sizeof(*s));
    s->svc = WP_SVC_NONE;
    s->head = -1;
    s->sym1 = -1;
    s->content = -1;
    s->context = -1;
    s->stage = -1;
    s->role = -1;
}

static void gh20_apply(wpu_gh20_t *ctx, const wp_step *s)
{
    if (ctx->st.priming) {
        wp_prime_step(&ctx->pool, &ctx->st, s);
    } else {
        wp_replay_step(&ctx->pool, &ctx->st, s);
    }
}

void wpu_gh20_init(wpu_gh20_t *ctx, int capacity, wp_eviction eviction,
                   wp_admission admission)
{
    gh20_zero(ctx, sizeof(*ctx));
    wp_state_init(&ctx->st, 1 /* observation */, 1 /* role */, 1 /* K */,
                  153 /* theta_q8 */, WP_SPEC_MASK_ALL, capacity, eviction,
                  WP_ADV_NONE, 0.0);
    wp_state_set_admission(&ctx->st, admission);
}

void wpu_gh20_set_prime(wpu_gh20_t *ctx, int priming)
{
    ctx->st.priming = priming ? 1 : 0;
    if (!ctx->st.priming) {
        ctx->st.nhist = 0;
    }
}

void wpu_gh20_note_bus(wpu_gh20_t *ctx, uint16_t addr, uint8_t data,
                       int is_read, unsigned delta)
{
    wp_step s;
    char content[24];
    char role[24];
    gh20_step_zero(&s);
    gh20_bus_content(content, sizeof(content), addr);
    gh20_role(role, sizeof(role), addr);
    s.kind = is_read ? WP_K_BUS_READ : WP_K_BUS_WRITE;
    s.content = (int16_t)wp_intern(&ctx->pool, content);
    s.sym1 = s.content;
    s.role = (int16_t)wp_intern(&ctx->pool, role);
    s.size = (int16_t)data;
    s.cycles = (double)delta;
    if (!ctx->st.priming) {
        ctx->baseline += (double)delta;
    }
    gh20_apply(ctx, &s);
}

void wpu_gh20_note_submit(wpu_gh20_t *ctx, uint8_t op,
                          uint16_t content_addr, uint16_t hash,
                          uint16_t size, unsigned delta)
{
    wp_step s;
    char content[24];
    char role[24];
    gh20_step_zero(&s);
    gh20_content(content, sizeof(content), hash);
    gh20_role(role, sizeof(role), content_addr);
    s.kind = WP_K_SLOT_SUBMIT;
    s.svc = gh20_svc(op);
    s.content = (int16_t)wp_intern(&ctx->pool, content);
    s.role = (int16_t)wp_intern(&ctx->pool, role);
    s.size = (int16_t)size;
    s.cycles = (double)delta;
    s.proto = 1;
    if (!ctx->st.priming) {
        ctx->baseline += (double)delta;
    }
    gh20_apply(ctx, &s);
}

int wpu_gh20_note_demand(wpu_gh20_t *ctx, uint8_t op,
                         uint16_t content_addr, uint16_t hash,
                         uint16_t size, unsigned delta)
{
    wp_step s;
    char content[24];
    char role[24];
    long before = ctx->st.accepted;
    gh20_step_zero(&s);
    gh20_content(content, sizeof(content), hash);
    gh20_role(role, sizeof(role), content_addr);
    s.kind = WP_K_MARKER;
    s.svc = gh20_svc(op);
    s.is_demand = 1;
    s.content = (int16_t)wp_intern(&ctx->pool, content);
    s.role = (int16_t)wp_intern(&ctx->pool, role);
    s.size = (int16_t)size;
    s.cycles = (double)delta;
    s.proto = 1;
    if (!ctx->st.priming) {
        ctx->baseline += (double)delta;
    }
    ctx->demands++;
    gh20_apply(ctx, &s);
    if (ctx->st.accepted != before) {
        ctx->served++;
        return 1;
    }
    return 0;
}

void wpu_gh20_flush(wpu_gh20_t *ctx)
{
    wp_flush_pending(&ctx->st);
}

double wpu_gh20_guest(const wpu_gh20_t *ctx)
{
    return ctx->st.guest;
}

#endif /* WPU_GH20_PREDICT */
