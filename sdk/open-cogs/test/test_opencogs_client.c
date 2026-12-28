/*
 * test_opencogs_client.c - golden transcript + adversarial fault harness.
 * Card side: the REAL firmware/open-cogs cogs_proto.c + cogs_bus_model.c
 * (every register access goes through the bus-model cycle phases).
 * Service core: the same drain/feed/service loop as bsp/rp2350/main.c.
 * Client side: sdk/open-cogs/src/opencogs_client.c.
 * Prints a deterministic transcript (compared against golden) and exits
 * non-zero on any failed check.
 */
#include <stdio.h>
#include <string.h>

#include "cogs_bus_model.h"
#include "cogs_proto.h"
#include "opencogs_client.h"

_Static_assert(OPENCOGS_ID_BYTE == COGS_ID_BYTE, "id drift");
_Static_assert(OPENCOGS_OPEN_VERSION == COGS_OPEN_VERSION, "ver drift");
_Static_assert(OPENCOGS_REG_GENERATION == COGS_OPEN_REG_GENERATION, "gen");
_Static_assert(OPENCOGS_OP_CAPS == COGS_OP_CAPS, "caps op drift");
_Static_assert(OPENCOGS_OP_ERROR == COGS_OP_ERROR, "err op drift");
_Static_assert(OPENCOGS_CAPS_PAYLOAD_BYTES == COGS_CAPS_PAYLOAD_BYTES, "len");
_Static_assert(OPENCOGS_FRAME_MAX_PAYLOAD == COGS_FRAME_MAX_PAYLOAD, "max");
_Static_assert(OPENCOGS_REG_DATA == COGS_REG_DATA &&
                   OPENCOGS_REG_STATUS == COGS_REG_STATUS &&
                   OPENCOGS_REG_CONTROL == COGS_REG_CONTROL &&
                   OPENCOGS_REG_ID == COGS_REG_ID &&
                   OPENCOGS_REG_VERSION == COGS_REG_VERSION &&
                   OPENCOGS_REG_SYNC == COGS_REG_SYNC,
               "reg map drift");
_Static_assert(OPENCOGS_STATUS_RX_AVAIL == COGS_STATUS_RX_AVAIL &&
                   OPENCOGS_STATUS_TX_READY == COGS_STATUS_TX_READY &&
                   OPENCOGS_STATUS_ERROR == COGS_STATUS_ERROR,
               "status drift");
_Static_assert(OPENCOGS_CONTROL_SOFT_RESET == COGS_CONTROL_SOFT_RESET &&
                   OPENCOGS_CONTROL_FLUSH_C2H == COGS_CONTROL_FLUSH_C2H &&
                   OPENCOGS_CONTROL_FLUSH_H2C == COGS_CONTROL_FLUSH_H2C,
               "control drift");
_Static_assert(OPENCOGS_WIRE_ERR_PARAM == COGS_WIRE_ERR_PARAM &&
                   OPENCOGS_WIRE_ERR_STATE == COGS_WIRE_ERR_STATE &&
                   OPENCOGS_WIRE_ERR_STALE == COGS_WIRE_ERR_STALE,
               "wire err drift");

static int checks_run;
static int checks_failed;
#define CHECK(c)                                                      \
    do {                                                              \
        checks_run++;                                                 \
        if (!(c)) {                                                   \
            checks_failed++;                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);       \
        }                                                             \
    } while (0)

/* ---- Card adapter over the real device + bus model ---- */
typedef struct {
    cogs_dev_t dev;
    cogs_bus_model_t bus;
    uint32_t ticks;
    uint32_t tick_step;
    int absent;           /* empty slot: all reads $FF, writes lost */
    int version_override; /* -1 = real */
    int service_stalled;  /* service core does not drain H2C */
    long reset_after_writes; /* -1 = never; /RESET pin after N writes */
    long writes;
    long reads;
    uint32_t fnv; /* FNV-1a over (dir,reg,val) bus trace */
    int conflict;
} card_t;

static card_t g_card; /* ~22 KiB: static, not stack */

static void fnv(card_t *c, uint8_t b)
{
    c->fnv = (c->fnv ^ b) * 16777619u;
}

static void service_step(card_t *c)
{
    uint8_t byte;
    unsigned n;
    if (c->service_stalled) {
        return;
    }
    (void)cogs_dev_ack_generation(&c->dev);
    cogs_ring_consumer_sync(&c->dev.h2c);
    for (n = 0; n < 64u && cogs_ring_pop(&c->dev.h2c, &byte) == COGS_OK;
         n++) {
        enum cogs_parse_event ev = cogs_proto_feed(&c->dev, byte);
        if (ev == COGS_EVENT_FRAME_READY &&
            cogs_proto_service_core_frame(&c->dev) == 0) {
            uint8_t e = COGS_WIRE_ERR_STATE; /* mirrors bsp main.c */
            (void)cogs_c2h_push_frame(&c->dev, COGS_OP_ERROR, &e, 1u);
        }
    }
}

static uint8_t card_read(void *ctx, uint8_t reg)
{
    card_t *c = ctx;
    uint8_t v;
    c->reads++;
    if (c->absent) {
        v = 0xFFu;
    } else {
        service_step(c);
        CHECK(cogs_bus_model_begin(&c->bus, (uint16_t)(0xC0E0u + reg),
                                   false) == COGS_OK);
        CHECK(cogs_bus_model_latch_address(&c->bus) == COGS_OK);
        CHECK(cogs_bus_model_drive_read(&c->bus, &c->dev) == COGS_OK);
        c->conflict |= cogs_bus_model_conflict(&c->bus);
        v = c->bus.driven_byte;
        CHECK(cogs_bus_model_end_cycle(&c->bus) == COGS_OK);
        if (reg == OPENCOGS_REG_VERSION && c->version_override >= 0) {
            v = (uint8_t)c->version_override;
        }
    }
    fnv(c, 'R');
    fnv(c, reg);
    fnv(c, v);
    return v;
}

static void card_write(void *ctx, uint8_t reg, uint8_t val)
{
    card_t *c = ctx;
    c->writes++;
    fnv(c, 'W');
    fnv(c, reg);
    fnv(c, val);
    if (c->absent) {
        return;
    }
    CHECK(cogs_bus_model_begin(&c->bus, (uint16_t)(0xC0E0u + reg), true) ==
          COGS_OK);
    CHECK(cogs_bus_model_latch_address(&c->bus) == COGS_OK);
    (void)cogs_bus_model_sample_write(&c->bus, &c->dev, val);
    c->conflict |= cogs_bus_model_conflict(&c->bus);
    CHECK(cogs_bus_model_end_cycle(&c->bus) == COGS_OK);
    if (c->reset_after_writes >= 0 && c->writes == c->reset_after_writes) {
        cogs_bus_model_reset_pin(&c->bus, &c->dev);
    }
    service_step(c);
}

static uint32_t card_now(void *ctx)
{
    card_t *c = ctx;
    c->ticks += c->tick_step;
    return c->ticks;
}

static const opencogs_bus_ops_t card_ops = {card_read, card_write, card_now,
                                            NULL};

static void card_setup(card_t *c, uint32_t start_ticks)
{
    memset(c, 0, sizeof(*c));
    cogs_dev_init(&c->dev);
    cogs_bus_model_init(&c->bus);
    c->ticks = start_ticks;
    c->tick_step = 1;
    c->version_override = -1;
    c->reset_after_writes = -1;
    c->fnv = 2166136261u;
}

static void T(const char *step, int rc, const card_t *c)
{
    printf("T %-26s rc=%d sync=%u w=%ld r=%ld\n", step, rc,
           (unsigned)(c->dev.sync & 0xFFu), c->writes, c->reads);
}

/* ---- Golden transcript ---- */
static void golden(void)
{
    card_t *c = &g_card;
    opencogs_client_t cl;
    opencogs_handle_t h;
    uint8_t buf[16];
    uint8_t op;
    uint16_t len;
    int rc;
    long w0;

    card_setup(c, 1000u);
    CHECK(opencogs_init(&cl, &card_ops, c) == OPENCOGS_OK);

    rc = opencogs_probe(&cl);
    T("probe", rc, c);
    CHECK(rc == OPENCOGS_OK && c->writes == 0); /* read-only probe */
    CHECK(cl.version == 0x86u && cl.reg_gen == 6u);

    rc = opencogs_query_caps(&cl, 10000u);
    T("caps", rc, c);
    CHECK(rc == OPENCOGS_OK);
    CHECK(cl.caps == cogs_caps() && cl.legacy_caps == cogs_legacy_caps());
    printf("T caps=0x%08lx legacy=0x%02x\n", (unsigned long)cl.caps,
           cl.legacy_caps);

    /* Malformed: $7F with a non-empty payload -> $7E PARAM. */
    buf[0] = 0x55u;
    rc = opencogs_send(&cl, OPENCOGS_OP_CAPS, buf, 1u, 10000u);
    CHECK(rc == OPENCOGS_OK);
    rc = opencogs_recv(&cl, &op, buf, sizeof(buf), &len, 10000u);
    T("malformed-caps", rc, c);
    CHECK(rc == OPENCOGS_E_WIRE && op == OPENCOGS_OP_ERROR &&
          cl.last_wire_err == OPENCOGS_WIRE_ERR_PARAM);

    /* Unknown opcode -> $7E STATE (services land in Phase 2B+). */
    rc = opencogs_send(&cl, 0x10u, NULL, 0u, 10000u);
    CHECK(rc == OPENCOGS_OK);
    rc = opencogs_recv(&cl, &op, buf, sizeof(buf), &len, 10000u);
    T("unknown-op", rc, c);
    CHECK(rc == OPENCOGS_E_WIRE && cl.last_wire_err == OPENCOGS_WIRE_ERR_STATE);

    /* Open a handle, then cancel a half-sent frame. */
    CHECK(opencogs_handle_open(&cl, &h) == OPENCOGS_OK);
    CHECK(opencogs_handle_check(&cl, &h) == OPENCOGS_OK);
    card_write(c, OPENCOGS_REG_DATA, 0x20u); /* op */
    card_write(c, OPENCOGS_REG_DATA, 0x05u); /* len lo: claims 5 */
    card_write(c, OPENCOGS_REG_DATA, 0x00u);
    card_write(c, OPENCOGS_REG_DATA, 0xAAu); /* 1 of 5 */
    CHECK(c->dev.parser.state == COGS_PARSE_PAYLOAD);
    rc = opencogs_cancel(&cl);
    T("cancel", rc, c);
    CHECK(rc == OPENCOGS_OK && c->dev.parser.state == COGS_PARSE_OPCODE);
    rc = opencogs_handle_check(&cl, &h);
    T("stale-after-cancel", rc, c);
    CHECK(rc == OPENCOGS_E_STALE);
    rc = opencogs_query_caps(&cl, 10000u);
    T("caps-after-cancel", rc, c);
    CHECK(rc == OPENCOGS_OK);

    /* Sticky error via raw oversize header, then soft-reset recovery. */
    card_write(c, OPENCOGS_REG_DATA, 0x21u);
    card_write(c, OPENCOGS_REG_DATA, 0x01u);
    card_write(c, OPENCOGS_REG_DATA, 0x08u); /* 0x801 = 2049 */
    CHECK((card_read(c, OPENCOGS_REG_STATUS) & OPENCOGS_STATUS_ERROR) != 0);
    CHECK(opencogs_handle_open(&cl, &h) == OPENCOGS_OK);
    w0 = c->writes;
    rc = opencogs_soft_reset(&cl);
    T("soft-reset", rc, c);
    CHECK(rc == OPENCOGS_OK && c->writes == w0 + 1);
    CHECK((card_read(c, OPENCOGS_REG_STATUS) & OPENCOGS_STATUS_ERROR) == 0);
    CHECK(opencogs_handle_check(&cl, &h) == OPENCOGS_E_STALE);
    CHECK(opencogs_handle_open(&cl, &h) == OPENCOGS_OK);
    CHECK(opencogs_handle_check(&cl, &h) == OPENCOGS_OK);
    rc = opencogs_query_caps(&cl, 10000u);
    T("caps-after-reset", rc, c);
    CHECK(rc == OPENCOGS_OK && cl.caps == cogs_caps());
    CHECK(!c->conflict);
    printf("T golden-bus-fnv=0x%08lx\n", (unsigned long)c->fnv);
}

/* ---- Adversarial fault matrix ---- */
static void faults(void)
{
    card_t *c = &g_card;
    opencogs_client_t cl;
    opencogs_handle_t h;
    static uint8_t big[2100];
    uint8_t buf[16];
    uint8_t op;
    uint16_t len;
    int rc;

    /* F1 absent card */
    card_setup(c, 0u);
    c->absent = 1;
    opencogs_init(&cl, &card_ops, c);
    rc = opencogs_probe(&cl);
    T("F1-absent", rc, c);
    CHECK(rc == OPENCOGS_E_ABSENT && c->writes == 0);
    CHECK(opencogs_query_caps(&cl, 10u) == OPENCOGS_E_STATE);
    CHECK(c->writes == 0);

    /* F2 legacy firmware: stock 1.51/1.55 and a foreign Open gen */
    {
        static const int vers[] = {0x04, 0x05, 0x85, 0x00};
        unsigned i;
        for (i = 0; i < sizeof(vers) / sizeof(vers[0]); i++) {
            card_setup(c, 0u);
            c->version_override = vers[i];
            opencogs_init(&cl, &card_ops, c);
            rc = opencogs_probe(&cl);
            CHECK(rc == OPENCOGS_E_LEGACY && c->writes == 0);
        }
        T("F2-legacy", rc, c);
    }

    /* F3 truncated C2H frame (header claims 10, 3 delivered) */
    card_setup(c, 0u);
    opencogs_init(&cl, &card_ops, c);
    CHECK(opencogs_probe(&cl) == OPENCOGS_OK);
    {
        static const uint8_t part[] = {0x7Fu, 10u, 0u, 1u, 2u, 3u};
        unsigned i;
        for (i = 0; i < sizeof(part); i++) {
            CHECK(cogs_ring_push(&c->dev.c2h, part[i]) == COGS_OK);
        }
    }
    rc = opencogs_recv(&cl, &op, buf, sizeof(buf), &len, 500u);
    T("F3-truncated", rc, c);
    CHECK(rc == OPENCOGS_E_TIMEOUT);
    CHECK(opencogs_cancel(&cl) == OPENCOGS_OK);
    CHECK(opencogs_query_caps(&cl, 10000u) == OPENCOGS_OK);

    /* F4 oversized: client refuses 2049 before touching the bus; a
     * reply bigger than the caller buffer flushes C2H. */
    {
        long w0 = c->writes;
        rc = opencogs_send(&cl, 0x30u, big, 2049u, 10000u);
        CHECK(rc == OPENCOGS_E_OVERSIZE && c->writes == w0);
    }
    CHECK(opencogs_send(&cl, OPENCOGS_OP_CAPS, NULL, 0u, 10000u) == 0);
    rc = opencogs_recv(&cl, &op, buf, 4u, &len, 10000u);
    T("F4-oversize", rc, c);
    CHECK(rc == OPENCOGS_E_OVERSIZE);
    CHECK(cogs_ring_count(&c->dev.c2h) == 0u);
    CHECK(opencogs_query_caps(&cl, 10000u) == OPENCOGS_OK);
    /* max-size 2048 frame is accepted by the card parser */
    CHECK(opencogs_send(&cl, 0x31u, big, 2048u, 100000u) == OPENCOGS_OK);
    rc = opencogs_recv(&cl, &op, buf, sizeof(buf), &len, 10000u);
    CHECK(rc == OPENCOGS_E_WIRE && cl.last_wire_err == OPENCOGS_WIRE_ERR_STATE);

    /* F5 mid-transfer /RESET */
    card_setup(c, 0u);
    opencogs_init(&cl, &card_ops, c);
    CHECK(opencogs_probe(&cl) == OPENCOGS_OK);
    CHECK(opencogs_handle_open(&cl, &h) == OPENCOGS_OK);
    c->reset_after_writes = 3; /* after op, len_lo, len_hi of a 4 B frame */
    memset(big, 0x5A, 4);
    CHECK(opencogs_send(&cl, 0x40u, big, 4u, 10000u) == OPENCOGS_OK);
    rc = opencogs_recv(&cl, &op, buf, sizeof(buf), &len, 300u);
    T("F5-mid-reset", rc, c);
    /* Payload bytes after reset re-frame as garbage; either a timeout or
     * a wire error is acceptable, but the generation MUST be visible. */
    CHECK(rc == OPENCOGS_E_TIMEOUT || rc == OPENCOGS_E_WIRE ||
          rc == OPENCOGS_E_PROTO);
    CHECK(c->dev.generation >= 1u);
    rc = opencogs_cancel(&cl);
    CHECK(opencogs_handle_check(&cl, &h) == OPENCOGS_E_STALE);
    CHECK(opencogs_query_caps(&cl, 10000u) == OPENCOGS_OK);

    /* F6 backpressure: service core stalled, H2C (4 KiB) fills */
    card_setup(c, 0u);
    opencogs_init(&cl, &card_ops, c);
    CHECK(opencogs_probe(&cl) == OPENCOGS_OK);
    c->service_stalled = 1;
    CHECK(opencogs_send(&cl, 0x50u, big, 2048u, 100000u) == OPENCOGS_OK);
    rc = opencogs_send(&cl, 0x50u, big, 2048u, 100000u);
    T("F6-backpressure", rc, c);
    CHECK(rc == OPENCOGS_E_TIMEOUT);
    CHECK(cogs_ring_is_full(&c->dev.h2c));
    CHECK(!c->dev.error_sticky); /* client never overran TX_READY */
    c->service_stalled = 0;
    CHECK(opencogs_soft_reset(&cl) == OPENCOGS_OK);
    CHECK(opencogs_query_caps(&cl, 10000u) == OPENCOGS_OK);

    /* F7 deadline expiry across 32-bit tick wrap */
    card_setup(c, 0xFFFFFFF0u);
    opencogs_init(&cl, &card_ops, c);
    CHECK(opencogs_probe(&cl) == OPENCOGS_OK);
    c->tick_step = 3;
    rc = opencogs_recv(&cl, &op, buf, sizeof(buf), &len, 40u);
    T("F7-deadline-wrap", rc, c);
    CHECK(rc == OPENCOGS_E_TIMEOUT);
    CHECK(c->ticks < 0x100u);        /* really wrapped */
    CHECK(c->reads >= 12 && c->reads < 40); /* ~40/3 polls, no early exit */
    CHECK(opencogs_query_caps(&cl, 10000u) == OPENCOGS_OK); /* wrap-safe ok */

    /* F8 concurrent generation bump by another agent */
    CHECK(opencogs_handle_open(&cl, &h) == OPENCOGS_OK);
    card_write(c, OPENCOGS_REG_CONTROL, OPENCOGS_CONTROL_SOFT_RESET);
    rc = opencogs_handle_check(&cl, &h);
    T("F8-concurrent-gen", rc, c);
    CHECK(rc == OPENCOGS_E_STALE &&
          cl.last_wire_err == OPENCOGS_WIRE_ERR_STALE);

    /* F9 NULL / bad params */
    CHECK(opencogs_init(NULL, &card_ops, c) == OPENCOGS_E_PARAM);
    CHECK(opencogs_init(&cl, NULL, c) == OPENCOGS_E_PARAM);
    {
        opencogs_bus_ops_t bad = card_ops;
        bad.now_ticks = NULL;
        CHECK(opencogs_init(&cl, &bad, c) == OPENCOGS_E_PARAM);
    }
    opencogs_init(&cl, &card_ops, c);
    CHECK(opencogs_send(&cl, 1u, NULL, 0u, 1u) == OPENCOGS_E_STATE);
    CHECK(opencogs_probe(&cl) == OPENCOGS_OK);
    CHECK(opencogs_send(&cl, 1u, NULL, 3u, 1u) == OPENCOGS_E_PARAM);
    CHECK(opencogs_recv(&cl, NULL, buf, 1u, &len, 1u) == OPENCOGS_E_PARAM);
    CHECK(opencogs_recv(&cl, &op, NULL, 4u, &len, 1u) == OPENCOGS_E_PARAM);
    CHECK(opencogs_recv(&cl, &op, buf, 1u, NULL, 1u) == OPENCOGS_E_PARAM);
    CHECK(opencogs_handle_open(&cl, NULL) == OPENCOGS_E_PARAM);
    h.valid = 0;
    CHECK(opencogs_handle_check(&cl, &h) == OPENCOGS_E_PARAM);
    CHECK(opencogs_probe(NULL) == OPENCOGS_E_PARAM);
    CHECK(opencogs_cancel(NULL) == OPENCOGS_E_PARAM);
    CHECK(opencogs_soft_reset(NULL) == OPENCOGS_E_PARAM);
    T("F9-params", 0, c);
    CHECK(!c->conflict);
}

int main(void)
{
    golden();
    faults();
    printf("opencogs-client: %d checks, %d failed\n", checks_run,
           checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
