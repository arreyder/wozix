/* A2-1888 (GitHub #20 Phase 7) host replay harness: drive the real
 * firmware slot glue (`wpu_firmware.c`, compiled with
 * -DWPU_RP2350=1 -DWPU_GH20_PREDICT=1) with the raw A2-1876 held-out
 * `.a2tr` bus records, against a mock MMIO layer, and compare the
 * predictor decisions with the Python reference golden rows that the
 * A2-1879 direct-port test asserts.
 *
 * Replay path (mirrors the reference `read_a2tr` record decode):
 *   - writes at $C0C0-$C0C6 and reads at $C0C8-$C0CE inside the
 *     16-byte slot window go through `wpu_bus_write`/`wpu_bus_read`
 *     (the platform entry, serving the mock register file), so the
 *     descriptor/readback decode of the glue is what is under test;
 *   - every other in-window record goes through `wpu_gh20_watch`;
 *   - SYNC/MARKER-flagged records are masked and out-of-window records
 *     dropped exactly like the reference reader; the harness also
 *     recomputes the reference's per-step FNV-1a 64 digest and
 *     compares it with the generator manifest.
 *
 * The mock MMIO layer is a 16-byte register file: `wpu_mmio_reset`
 * clears it and the harness pokes the recorded byte before a read so
 * the glue observes exactly the bus data the capture carries.
 *
 *   ./a21888-glue-replay CAPTUREDIR
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wpu_firmware.h"
#include "wpu_mmio.h"

#include "build/a21888-golden.h"

typedef unsigned long long u64;

static int checks;
static int failures;

#define CHECK(cond, name) \
    do { \
        checks++; \
        if (!(cond)) { \
            failures++; \
            printf("FAIL %s\n", (name)); \
        } \
    } while (0)

/* ------------------------------------------------------------------ */
/* mock MMIO layer: a 16-byte register file, no engines               */
/* ------------------------------------------------------------------ */

static uint8_t mock_regs[WPU_WINDOW_LEN];

static void mock_poke(unsigned off, uint8_t val)
{
    mock_regs[off & (WPU_WINDOW_LEN - 1u)] = val;
}

void wpu_mmio_reset(wpu_mmio_t *m)
{
    (void)m;
    memset(mock_regs, 0, sizeof(mock_regs));
}

uint8_t wpu_mmio_read(const wpu_mmio_t *m, unsigned reg)
{
    (void)m;
    return mock_regs[reg & (WPU_WINDOW_LEN - 1u)];
}

void wpu_mmio_write(wpu_mmio_t *m, unsigned reg, uint8_t val)
{
    (void)m;
    mock_regs[reg & (WPU_WINDOW_LEN - 1u)] = val;
}

/* ------------------------------------------------------------------ */
/* .a2tr record replay (reference digest semantics)                   */
/* ------------------------------------------------------------------ */

#define A2TR_MAGIC 0x32525441u
#define A2TR_FLAG_SYNC 0x02u
#define A2TR_FLAG_MARKER 0x40u
#define A2TR_FLAG_RESERVED 0x80u

typedef struct {
    u64 digest;
    long steps;
    long masked;
    long dropped;
} replay_s;

static uint16_t rd_u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static u64 fnv_feed(u64 h, const uint8_t *b, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

static u64 fnv_proto(u64 h, uint8_t tag, uint16_t addr, uint16_t data)
{
    uint8_t b[5];
    b[0] = tag;
    b[1] = (uint8_t)(addr & 0xFFu);
    b[2] = (uint8_t)(addr >> 8);
    b[3] = (uint8_t)(data & 0xFFu);
    b[4] = (uint8_t)(data >> 8);
    return fnv_feed(h, b, 5);
}

static u64 fnv_bus(u64 h, int is_read, uint16_t addr, uint8_t dat)
{
    uint8_t b[4];
    b[0] = is_read ? 1u : 0u;
    b[1] = (uint8_t)(addr & 0xFFu);
    b[2] = (uint8_t)(addr >> 8);
    b[3] = dat;
    return fnv_feed(h, b, 4);
}

static int replay_file(const char *path, replay_s *rs)
{
    FILE *f = fopen(path, "rb");
    uint8_t hdr[48];
    uint8_t rec[8];
    uint8_t desc[7];
    uint8_t rb[7];
    unsigned ndesc = 0;
    unsigned nrb = 0;
    uint64_t recorded;
    uint64_t i;
    u64 h = 14695981039346656037ull;

    if (f == NULL) {
        return 0;
    }
    memset(rs, 0, sizeof(*rs));
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return 0;
    }
    if (rd_u32le(hdr) != A2TR_MAGIC || rd_u16le(hdr + 4) != 1u ||
        rd_u16le(hdr + 6) != 48u || rd_u16le(hdr + 8) != 8u ||
        rd_u16le(hdr + 10) != 0u) {
        fclose(f);
        return 0;
    }
    recorded = (uint64_t)rd_u32le(hdr + 24) |
               ((uint64_t)rd_u32le(hdr + 28) << 32);
    for (i = 0; i < recorded; i++) {
        uint32_t delta;
        uint16_t addr;
        uint8_t dat, flags;
        int is_read;
        if (fread(rec, 1, sizeof(rec), f) != sizeof(rec)) {
            fclose(f);
            return 0;
        }
        delta = rd_u32le(rec);
        addr = rd_u16le(rec + 4);
        dat = rec[6];
        flags = rec[7];
        if ((flags & A2TR_FLAG_RESERVED) ||
            (flags & (uint8_t)~0x7Fu)) {
            fclose(f);
            return 0;
        }
        if (flags & (A2TR_FLAG_SYNC | A2TR_FLAG_MARKER)) {
            rs->masked++;
            continue;
        }
        if (addr < 0xC000u || addr > 0xC0FFu) {
            rs->dropped++;
            continue;
        }
        is_read = (flags & 0x01u) != 0;
        if (addr >= 0xC0C0u && addr < 0xC0D0u) {
            unsigned off = (unsigned)(addr - 0xC0C0u);
            if (is_read) {
                mock_poke(off, dat);
                (void)wpu_bus_read(off, delta);
            } else {
                wpu_bus_write(off, dat, delta);
            }
        } else {
            wpu_gh20_watch(addr, dat, is_read, delta);
        }
        /* reference digest rules (kind, address, data per emitted step) */
        if (!is_read && addr >= 0xC0C0u && addr <= 0xC0C6u) {
            desc[ndesc++] = dat;
            if (ndesc == 7u) {
                uint8_t op = desc[0];
                uint16_t a = rd_u16le(&desc[1]);
                uint16_t hh = rd_u16le(&desc[3]);
                if (op >= 1u && op <= 3u && a != 0u) {
                    h = fnv_proto(h, 2u, a, hh);
                    rs->steps++;
                }
                ndesc = 0u;
            }
            continue;
        }
        if (is_read && addr >= 0xC0C8u && addr <= 0xC0CEu) {
            rb[nrb++] = dat;
            if (nrb == 7u) {
                uint8_t op = rb[0];
                uint16_t a = rd_u16le(&rb[1]);
                uint16_t hh = rd_u16le(&rb[3]);
                if (op >= 1u && op <= 3u && a != 0u) {
                    h = fnv_proto(h, 3u, a, hh);
                    rs->steps++;
                }
                nrb = 0u;
            }
            continue;
        }
        h = fnv_bus(h, is_read, addr, dat);
        rs->steps++;
    }
    fclose(f);
    rs->digest = h;
    return 1;
}

/* ------------------------------------------------------------------ */
/* golden comparison                                                  */
/* ------------------------------------------------------------------ */

static wp_eviction eviction_from_name(const char *s)
{
    if (strcmp(s, "lru") == 0) return WP_EV_LRU;
    if (strcmp(s, "decay") == 0) return WP_EV_DECAY;
    if (strcmp(s, "pinned-lru") == 0) return WP_EV_PINNED_LRU;
    return WP_EV_NONE;
}

static wp_admission admission_from_name(const char *s)
{
    return strcmp(s, "replace") == 0 ? WP_ADM_REPLACE : WP_ADM_REFUSE;
}

static void check_manifest(const char *file, const replay_s *rs)
{
    int i;
    char name[160];
    const a21888_manifest_t *m = NULL;

    for (i = 0; i < A21888_MANIFEST_N; i++) {
        if (strcmp(A21888_MANIFEST[i].file, file) == 0) {
            m = &A21888_MANIFEST[i];
        }
    }
    if (m == NULL) {
        snprintf(name, sizeof(name), "%s in manifest", file);
        CHECK(0, name);
        return;
    }
    snprintf(name, sizeof(name), "%s steps", file);
    CHECK(rs->steps == m->steps, name);
    snprintf(name, sizeof(name), "%s masked", file);
    CHECK(rs->masked == m->masked, name);
    snprintf(name, sizeof(name), "%s dropped", file);
    CHECK(rs->dropped == m->dropped, name);
    snprintf(name, sizeof(name), "%s decode digest", file);
    CHECK(rs->digest == strtoull(m->digest, NULL, 16), name);
    printf("  %-22s steps=%-3ld masked=%-2ld dropped=%-2ld digest=%016llx\n",
           file, rs->steps, rs->masked, rs->dropped, rs->digest);
}

int main(int argc, char **argv)
{
    int i;
    if (argc < 2) {
        fprintf(stderr, "usage: %s CAPTUREDIR\n", argv[0]);
        return 2;
    }
    printf("A2-1888 GH20 slot-glue replay (mock MMIO; capacity 64; "
           "prime=train, eval=eval)\n");
    printf("%-9s %-10s %-8s %5s %5s %5s %5s %5s %5s %12s %s\n",
           "family", "eviction", "admission", "specs", "ready", "acc",
           "misp", "ref", "repl", "net", "result");
    for (i = 0; i < GH20_GOLDEN_N; i++) {
        const gh20_golden_t *g = &GH20_GOLDEN[i];
        wpu_gh20_t *ctx;
        replay_s tr, ev;
        char tpath[512], epath[512], tbase[128], ebase[128];
        char name[192];
        long long net;
        int ok;

        wpu_firmware_init();   /* binds the mock register file */
        snprintf(tbase, sizeof(tbase), "train-%s.a2tr", g->family);
        snprintf(ebase, sizeof(ebase), "eval-%s.a2tr", g->family);
        snprintf(tpath, sizeof(tpath), "%s/%s", argv[1], tbase);
        snprintf(epath, sizeof(epath), "%s/%s", argv[1], ebase);
        printf("[%s %s %s]\n", g->family, g->ev, g->adm);
        ctx = wpu_gh20_slot_ctx();
        wpu_gh20_init(ctx, 64, eviction_from_name(g->ev),
                      admission_from_name(g->adm));
        wpu_gh20_set_prime(ctx, 1);
        ok = replay_file(tpath, &tr);
        snprintf(name, sizeof(name), "%s %s train replay", g->family, g->ev);
        CHECK(ok, name);
        check_manifest(tbase, &tr);
        wpu_gh20_set_prime(ctx, 0);
        ok = replay_file(epath, &ev);
        snprintf(name, sizeof(name), "%s %s eval replay", g->family, g->ev);
        CHECK(ok, name);
        check_manifest(ebase, &ev);
        wpu_gh20_flush(ctx);
        net = (long long)((ctx->baseline - ctx->st.guest) * 1000.0 + 0.5);

        snprintf(name, sizeof(name), "%s/%s/%s specs", g->family, g->ev,
                 g->adm);
        CHECK(ctx->st.specs == g->specs, name);
        snprintf(name, sizeof(name), "%s/%s/%s ready", g->family, g->ev,
                 g->adm);
        CHECK(ctx->st.ready == g->ready, name);
        snprintf(name, sizeof(name), "%s/%s/%s accepted", g->family, g->ev,
                 g->adm);
        CHECK(ctx->st.accepted == g->acc, name);
        snprintf(name, sizeof(name), "%s/%s/%s mispredicts", g->family,
                 g->ev, g->adm);
        CHECK(ctx->st.mispredicts == g->misp, name);
        snprintf(name, sizeof(name), "%s/%s/%s refused", g->family, g->ev,
                 g->adm);
        CHECK(ctx->st.refused == g->ref, name);
        snprintf(name, sizeof(name), "%s/%s/%s replaced", g->family, g->ev,
                 g->adm);
        CHECK(ctx->st.replaced == g->repl, name);
        snprintf(name, sizeof(name), "%s/%s/%s net", g->family, g->ev,
                 g->adm);
        CHECK(net == g->net, name);
        printf("%-9s %-10s %-8s %5ld %5ld %5ld %5ld %5ld %5ld %12lld %s\n",
               g->family, g->ev, g->adm, ctx->st.specs, ctx->st.ready,
               ctx->st.accepted, ctx->st.mispredicts, ctx->st.refused,
               ctx->st.replaced, net,
               (ctx->st.specs == g->specs && ctx->st.ready == g->ready &&
                ctx->st.accepted == g->acc &&
                ctx->st.mispredicts == g->misp &&
                ctx->st.refused == g->ref &&
                ctx->st.replaced == g->repl && net == g->net)
                   ? "OK" : "MISMATCH");
        printf("  hits=%ld misses=%ld late=%ld demands=%ld served=%ld "
               "baseline=%.0f guest=%.0f\n", ctx->st.hits, ctx->st.misses,
               ctx->st.late, ctx->st.demands, ctx->served, ctx->baseline,
               ctx->st.guest);
    }
    printf("A2-1888 GH20 glue replay: %d checks, %d failures\n", checks,
           failures);
    return failures == 0 ? 0 : 1;
}
