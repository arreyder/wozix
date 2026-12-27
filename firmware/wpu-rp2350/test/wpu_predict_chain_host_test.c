/* A2-3867 host test: validated predictive service-chain coordinator.
 *
 * Drives the GH20 predictor port through masked submit/demand events,
 * prepares real CRC32/SHA-256 results with the Slot-1 fast-plane
 * register model, and asserts the fail-closed validation contract.
 * `ORACLE`/`VECTOR` lines are independently checked by
 * scripts/host-tests.d/test-a2-3867-wpu-predict-service-chain.py
 * against Python zlib/hashlib. */
#include <stdio.h>
#include <string.h>

#include "wpu_predict_chain.h"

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

/* Must match the Python oracle in the host drop-in. */
static void fill_data(uint8_t *p, uint16_t n, unsigned seed)
{
    unsigned i;
    for (i = 0; i < n; i++) {
        p[i] = (uint8_t)(((i * 37u) + (seed * 11u) + ((i >> 3) * 5u)) & 0xFFu);
    }
}

static void emit_oracle(const char *label, uint8_t op, uint16_t len,
                        unsigned seed, const uint8_t *digest, uint16_t dlen)
{
    uint16_t i;
    printf("ORACLE %s %s %u %u ",
           label, op == WPU_GH20_OP_CRC32 ? "crc32" : "sha256", len, seed);
    for (i = 0; i < dlen; i++) {
        printf("%02x", digest[i]);
    }
    printf("\n");
}

static void emit_vector(const char *label, uint8_t op, const char *text,
                        const uint8_t *digest, uint16_t dlen)
{
    uint16_t i;
    printf("VECTOR %s %s %s ",
           label, op == WPU_GH20_OP_CRC32 ? "crc32" : "sha256", text);
    for (i = 0; i < dlen; i++) {
        printf("%02x", digest[i]);
    }
    printf("\n");
}

/* Reactive reference through a clean coordinator (no trained state, no
 * pending ticket, so wpc_demand always runs the backend). */
static int reactive_digest(const uint8_t *data, uint16_t len, uint8_t op,
                           uint16_t role, uint16_t hash,
                           uint8_t *out, uint16_t *out_len)
{
    wpu_predict_chain_t c;
    uint8_t served = 0xFF;
    int rc;
    wpc_init(&c);
    if (wpc_bind_content(&c, hash, data, len) != WPC_OK) {
        return -1;
    }
    rc = wpc_demand(&c, op, role, hash, len, 1000u, out, out_len, &served);
    if (rc != WPC_OK || served != 0u || c.stats.recomputed != 1u ||
        c.stats.served != 0u || c.stats.predictor_disagreements != 0u) {
        return -1;
    }
    return 0;
}

static int digest_matches(const uint8_t *a, uint16_t alen,
                          const uint8_t *b, uint16_t blen)
{
    return alen == blen && memcmp(a, b, alen) == 0;
}

static wpc_content_t *find_content(wpu_predict_chain_t *c, uint16_t hash)
{
    int i;
    for (i = 0; i < WPC_MAX_CONTENTS; i++) {
        if (c->contents[i].used && c->contents[i].hash == hash) {
            return &c->contents[i];
        }
    }
    return NULL;
}

static int find_used_spec(const wpu_predict_chain_t *c)
{
    int i;
    for (i = 0; i < WPC_MAX_SPECS; i++) {
        if (c->specs[i].used) {
            return i;
        }
    }
    return -1;
}

static void test_known_vectors(void)
{
    static wpu_predict_chain_t c;
    static uint8_t out[WPC_MAX_RESULT];
    uint8_t bytes[] = "123456789";
    uint16_t olen = 0;
    uint8_t served = 0;
    const uint8_t crc_want[4] = {0x26u, 0x39u, 0xF4u, 0xCBu};
    static const uint8_t sha_want[32] = {
        0x15u, 0xe2u, 0xb0u, 0xd3u, 0xc3u, 0x38u, 0x91u, 0xebu,
        0xb0u, 0xf1u, 0xefu, 0x60u, 0x9eu, 0xc4u, 0x19u, 0x42u,
        0x0cu, 0x20u, 0xe3u, 0x20u, 0xceu, 0x94u, 0xc6u, 0x5fu,
        0xbcU, 0x8cu, 0x33u, 0x12u, 0x44u, 0x8eu, 0xb2u, 0x25u
    };

    wpc_init(&c);
    CHECK(sizeof(bytes) - 1u == 9u, "vector length");
    CHECK(wpc_bind_content(&c, 0x0101u, bytes,
                           (uint16_t)(sizeof(bytes) - 1u)) == WPC_OK,
          "bind crc vector");
    CHECK(wpc_demand(&c, WPU_GH20_OP_CRC32, 0x0300u, 0x0101u, 9u, 1000u,
                     out, &olen, &served) == WPC_OK, "vector crc demand");
    CHECK(served == 0u && olen == 4u && memcmp(out, crc_want, 4u) == 0,
          "vector crc32 bytes");
    emit_vector("vector-crc32", WPU_GH20_OP_CRC32, "123456789", out, olen);

    CHECK(wpc_bind_content(&c, 0x0102u, bytes,
                           (uint16_t)(sizeof(bytes) - 1u)) == WPC_OK,
          "bind sha vector");
    CHECK(wpc_demand(&c, WPU_GH20_OP_SHA256, 0x0300u, 0x0102u, 9u, 1000u,
                     out, &olen, &served) == WPC_OK, "vector sha demand");
    CHECK(served == 0u && olen == 32u && memcmp(out, sha_want, 32u) == 0,
          "vector sha256 bytes");
    emit_vector("vector-sha256", WPU_GH20_OP_SHA256, "123456789", out, olen);
    CHECK(c.stats.demands == 2u && c.stats.recomputed == 2u &&
          c.stats.served == 0u && c.stats.predictor_disagreements == 0u,
          "vector stats");
}

static uint32_t bitwise_crc32(const uint8_t *p, uint16_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    uint16_t i;
    int bit;
    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (bit = 0; bit < 8; bit++) {
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static void test_streaming_matrix(void)
{
    static const uint16_t lens[] = {1u, 55u, 56u, 63u, 64u, 65u,
                                    511u, 512u, 513u, 4096u, 4097u};
    static uint8_t data[4097];
    static uint8_t sha_ref[32];
    static wpu_predict_chain_t c;
    static uint8_t out[WPC_MAX_RESULT];
    unsigned k;

    for (k = 0; k < sizeof(lens) / sizeof(lens[0]); k++) {
        uint16_t len = lens[k];
        uint16_t olen = 0;
        uint16_t hash = (uint16_t)(0x4000u + k);
        unsigned seed = 40u + k;
        uint32_t crc;
        uint8_t served = 0xB0u;
        char label[32];

        fill_data(data, len, seed);
        wpc_init(&c);
        CHECK(wpc_bind_content(&c, hash, data, len) == WPC_OK,
              "stream bind");
        CHECK(wpc_demand(&c, WPU_GH20_OP_CRC32, 0x0400u, hash, len, 1000u,
                         out, &olen, &served) == WPC_OK,
              "stream crc demand");
        crc = bitwise_crc32(data, len);
        CHECK(served == 0u && olen == 4u &&
              out[0] == (uint8_t)crc &&
              out[1] == (uint8_t)(crc >> 8) &&
              out[2] == (uint8_t)(crc >> 16) &&
              out[3] == (uint8_t)(crc >> 24),
              "stream crc bytes");
        snprintf(label, sizeof(label), "stream-crc-%u", len);
        emit_oracle(label, WPU_GH20_OP_CRC32, len, seed, out, olen);

        CHECK(wpc_demand(&c, WPU_GH20_OP_SHA256, 0x0400u, hash, len, 1000u,
                         out, &olen, &served) == WPC_OK,
              "stream sha demand");
        wpu_s1f_sha256(data, len, sha_ref);
        CHECK(served == 0u && olen == 32u &&
              memcmp(out, sha_ref, 32u) == 0, "stream sha bytes");
        snprintf(label, sizeof(label), "stream-sha-%u", len);
        emit_oracle(label, WPU_GH20_OP_SHA256, len, seed, out, olen);
        CHECK(c.stats.demands == 2u && c.stats.recomputed == 2u &&
              c.stats.served == 0u && c.stats.predictor_disagreements == 0u,
              "stream stats");
    }
}

static void test_chain_serving(void)
{
    static const uint8_t ops[4] = {
        WPU_GH20_OP_CRC32, WPU_GH20_OP_SHA256,
        WPU_GH20_OP_CRC32, WPU_GH20_OP_SHA256
    };
    static const uint16_t roles[4] = {0x0200u, 0x0210u, 0x0220u, 0x0230u};
    static const uint16_t hashes[4] = {0x1001u, 0x1002u, 0x1003u, 0x1004u};
    static const uint16_t sizes[4] = {256u, 128u, 512u, 64u};
    static const unsigned seeds[4] = {1u, 2u, 3u, 4u};
    static uint8_t data[4][512];
    static uint8_t out[4][WPC_MAX_RESULT];
    static uint8_t ref[WPC_MAX_RESULT];
    static wpu_predict_chain_t c;
    uint16_t olen[4];
    uint16_t rlen = 0;
    uint8_t served[4];
    long b_specs, b_acc, b_misp, b_ref0, b_ref1, b_ref2;
    int i;

    wpc_init(&c);
    for (i = 0; i < 4; i++) {
        fill_data(data[i], sizes[i], seeds[i]);
        CHECK(wpc_bind_content(&c, hashes[i], data[i], sizes[i]) == WPC_OK,
              "chain bind");
    }
    wpc_set_prime(&c, 0);
    for (i = 0; i < 3; i++) {
        int k;
        for (k = 0; k < 4; k++) {
            CHECK(wpc_submit(&c, ops[k], roles[k], hashes[k], sizes[k],
                             3000u) == WPC_OK, "chain warmup submit");
        }
    }
    wpc_flush(&c);
    wpc_set_prime(&c, 0);
    wpc_reset_stats(&c);
    b_specs = c.gh20.st.specs;
    b_acc = c.gh20.st.accepted;
    b_misp = c.gh20.st.mispredicts;
    b_ref0 = c.gh20.st.ref_identity;
    b_ref1 = c.gh20.st.ref_owner;
    b_ref2 = c.gh20.st.ref_generation;

    for (i = 0; i < 4; i++) {
        uint16_t want = ops[i] == WPU_GH20_OP_CRC32 ? 4u : 32u;
        char label[32];
        CHECK(wpc_submit(&c, ops[i], roles[i], hashes[i], sizes[i],
                         3000u) == WPC_OK, "chain submit");
        CHECK(wpc_demand(&c, ops[i], roles[i], hashes[i], sizes[i], 1000u,
                         out[i], &olen[i], &served[i]) == WPC_OK,
              "chain demand");
        CHECK(olen[i] == want, "chain digest length");
        CHECK(reactive_digest(data[i], sizes[i], ops[i], roles[i],
                              hashes[i], ref, &rlen) == 0 &&
              digest_matches(out[i], olen[i], ref, rlen),
              "chain digest matches reactive");
        snprintf(label, sizeof(label), "chain-%d-%s", i,
                 ops[i] == WPU_GH20_OP_CRC32 ? "crc32" : "sha256");
        emit_oracle(label, ops[i], sizes[i], seeds[i], out[i], olen[i]);
    }
    CHECK(served[0] == 0u && served[1] == 1u &&
          served[2] == 1u && served[3] == 1u, "chain served pattern");
    CHECK(c.stats.demands == 4u && c.stats.prepared == 3u &&
          c.stats.served == 3u && c.stats.recomputed == 1u &&
          c.stats.early_starts == 3u && c.stats.wasted_prep == 0u &&
          c.stats.predictor_disagreements == 0u, "chain stats");
    CHECK(c.gh20.st.specs - b_specs == 3 &&
          c.gh20.st.accepted - b_acc == 3 &&
          c.gh20.st.mispredicts - b_misp == 0 &&
          c.gh20.st.ref_identity - b_ref0 == 0 &&
          c.gh20.st.ref_owner - b_ref1 == 0 &&
          c.gh20.st.ref_generation - b_ref2 == 0,
          "chain predictor parity");
    printf("STATS chain prepared=%lu served=%lu recomputed=%lu "
           "early_starts=%lu wasted=%lu disagreements=%lu "
           "predictor_specs=%ld predictor_accepted=%ld\n",
           c.stats.prepared, c.stats.served, c.stats.recomputed,
           c.stats.early_starts, c.stats.wasted_prep,
           c.stats.predictor_disagreements,
           c.gh20.st.specs - b_specs, c.gh20.st.accepted - b_acc);
}

static void train_same_block(wpu_predict_chain_t *c, uint16_t role,
                             uint16_t hash, uint16_t size)
{
    int r;
    wpc_set_prime(c, 0);
    for (r = 0; r < 3; r++) {
        CHECK(wpc_submit(c, WPU_GH20_OP_CRC32, role, hash, size, 3000u)
              == WPC_OK, "train crc submit");
        CHECK(wpc_submit(c, WPU_GH20_OP_SHA256, role, hash, size, 3000u)
              == WPC_OK, "train sha submit");
    }
    wpc_flush(c);
    wpc_set_prime(c, 0);
    wpc_reset_stats(c);
}

static void test_stale_generation(void)
{
    static wpu_predict_chain_t c;
    static uint8_t data[256];
    static uint8_t out[WPC_MAX_RESULT];
    static uint8_t ref[WPC_MAX_RESULT];
    uint16_t olen = 0;
    uint16_t rlen = 0;
    uint8_t served = 0xAAu;
    long ref_gen;

    fill_data(data, 256u, 5u);
    wpc_init(&c);
    CHECK(wpc_bind_content(&c, 0x2001u, data, 256u) == WPC_OK,
          "stale bind");
    train_same_block(&c, 0x0300u, 0x2001u, 256u);
    ref_gen = c.gh20.st.ref_generation;
    CHECK(wpc_submit(&c, WPU_GH20_OP_CRC32, 0x0300u, 0x2001u, 256u,
                     2000u) == WPC_OK, "stale submit");
    CHECK(c.stats.prepared == 1u, "stale prepared before write");
    /* Mutate bytes and announce the write: generation bumps and the
     * prepared SHA-256 result is invalidated. */
    fill_data(data, 256u, 12u);
    CHECK(wpc_note_content_write(&c, 0x2001u) == WPC_OK, "stale write");
    CHECK(c.stats.wasted_prep >= 1u, "stale write wastes prep");
    CHECK(wpc_demand(&c, WPU_GH20_OP_SHA256, 0x0300u, 0x2001u, 256u, 1000u,
                     out, &olen, &served) == WPC_OK, "stale demand");
    CHECK(served == 0u && olen == 32u &&
          reactive_digest(data, 256u, WPU_GH20_OP_SHA256, 0x0300u,
                          0x2001u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen), "stale recomputed bytes");
    CHECK(c.stats.stale_rejects >= 1u &&
          c.stats.predictor_disagreements == 0u &&
          c.gh20.st.ref_generation - ref_gen >= 1,
          "stale fail closed");
    emit_oracle("stale-sha256", WPU_GH20_OP_SHA256, 256u, 12u, out, olen);
}

static void test_owner_poison(void)
{
    static wpu_predict_chain_t c;
    static uint8_t data[128];
    static uint8_t out[WPC_MAX_RESULT];
    static uint8_t ref[WPC_MAX_RESULT];
    uint16_t olen = 0;
    uint16_t rlen = 0;
    uint8_t served = 0xAAu;
    long ref_owner;

    fill_data(data, 128u, 21u);
    wpc_init(&c);
    CHECK(wpc_bind_content(&c, 0x3001u, data, 128u) == WPC_OK,
          "owner bind");
    train_same_block(&c, 0x0500u, 0x3001u, 128u);
    ref_owner = c.gh20.st.ref_owner;
    c.gh20.st.adversary = WP_ADV_WRONG_OWNER;
    CHECK(wpc_submit(&c, WPU_GH20_OP_CRC32, 0x0500u, 0x3001u, 128u,
                     2000u) == WPC_OK, "owner submit");
    CHECK(c.stats.prepared == 0u && c.stats.early_starts == 0u,
          "owner poison never prepares");
    CHECK(wpc_demand(&c, WPU_GH20_OP_SHA256, 0x0500u, 0x3001u, 128u, 1000u,
                     out, &olen, &served) == WPC_OK, "owner demand");
    CHECK(served == 0u && olen == 32u &&
          reactive_digest(data, 128u, WPU_GH20_OP_SHA256, 0x0500u,
                          0x3001u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen), "owner recomputed bytes");
    CHECK(c.stats.owner_rejects == 1u &&
          c.stats.predictor_disagreements == 0u &&
          c.gh20.st.ref_owner - ref_owner >= 1, "owner fail closed");
    c.gh20.st.adversary = WP_ADV_NONE;
    emit_oracle("owner-sha256", WPU_GH20_OP_SHA256, 128u, 21u, out, olen);
}

static void test_identity_and_size_miss(void)
{
    static wpu_predict_chain_t c;
    static uint8_t d0[256];
    static uint8_t d1[256];
    static uint8_t out[WPC_MAX_RESULT];
    static uint8_t ref[WPC_MAX_RESULT];
    uint16_t olen = 0;
    uint16_t rlen = 0;
    uint8_t served = 0xAAu;

    fill_data(d0, 256u, 21u);
    fill_data(d1, 256u, 22u);
    wpc_init(&c);
    CHECK(wpc_bind_content(&c, 0x3101u, d0, 256u) == WPC_OK &&
          wpc_bind_content(&c, 0x3102u, d1, 256u) == WPC_OK,
          "identity bind");
    train_same_block(&c, 0x0500u, 0x3101u, 256u);
    CHECK(wpc_submit(&c, WPU_GH20_OP_CRC32, 0x0500u, 0x3101u, 256u,
                     2000u) == WPC_OK, "identity submit");
    CHECK(c.stats.prepared == 1u, "identity prep for trained block");
    /* Same role/size but another content hash: no matching ticket. */
    CHECK(wpc_demand(&c, WPU_GH20_OP_SHA256, 0x0500u, 0x3102u, 256u, 1000u,
                     out, &olen, &served) == WPC_OK, "identity demand");
    CHECK(served == 0u && olen == 32u &&
          reactive_digest(d1, 256u, WPU_GH20_OP_SHA256, 0x0500u,
                          0x3102u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen), "identity miss bytes");
    CHECK(c.stats.identity_misses == 1u &&
          c.stats.predictor_disagreements == 0u, "identity miss stats");
    emit_oracle("identity-miss-sha256", WPU_GH20_OP_SHA256, 256u, 22u,
                out, olen);

    /* Same content hash but a different size than the pending ticket. */
    CHECK(wpc_demand(&c, WPU_GH20_OP_SHA256, 0x0500u, 0x3101u, 128u, 1000u,
                     out, &olen, &served) == WPC_OK, "size miss demand");
    CHECK(served == 0u && olen == 32u &&
          reactive_digest(d0, 128u, WPU_GH20_OP_SHA256, 0x0500u,
                          0x3101u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen), "size miss bytes");
    CHECK(c.stats.identity_misses == 2u &&
          c.stats.predictor_disagreements == 0u, "size miss stats");
    emit_oracle("size-miss-sha256", WPU_GH20_OP_SHA256, 128u, 21u,
                out, olen);
    wpc_flush(&c);
}

static void test_not_ready(void)
{
    static wpu_predict_chain_t c;
    static uint8_t data[4096];
    static uint8_t out[WPC_MAX_RESULT];
    static uint8_t ref[WPC_MAX_RESULT];
    uint16_t olen = 0;
    uint16_t rlen = 0;
    uint8_t served = 0xAAu;

    fill_data(data, 4096u, 31u);
    wpc_init(&c);
    CHECK(wpc_bind_content(&c, 0x5001u, data, 4096u) == WPC_OK,
          "notready bind");
    train_same_block(&c, 0x0600u, 0x5001u, 4096u);
    CHECK(wpc_submit(&c, WPU_GH20_OP_CRC32, 0x0600u, 0x5001u, 4096u,
                     10u) == WPC_OK, "notready submit");
    CHECK(c.stats.prepared == 1u, "notready prep exists");
    CHECK(wpc_demand(&c, WPU_GH20_OP_SHA256, 0x0600u, 0x5001u, 4096u, 10u,
                     out, &olen, &served) == WPC_OK, "notready demand");
    CHECK(served == 0u && olen == 32u &&
          reactive_digest(data, 4096u, WPU_GH20_OP_SHA256, 0x0600u,
                          0x5001u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen), "notready bytes");
    CHECK(c.stats.not_ready == 1u && c.stats.wasted_prep >= 1u &&
          c.stats.predictor_disagreements == 0u, "notready fail closed");
    emit_oracle("not-ready-sha256", WPU_GH20_OP_SHA256, 4096u, 31u,
                out, olen);
}

static void test_direct_demand_readiness_boundary(void)
{
    static uint8_t data[256];
    static uint8_t out[WPC_MAX_RESULT];
    static uint8_t ref[WPC_MAX_RESULT];
    static wpu_predict_chain_t early;
    static wpu_predict_chain_t ready;
    uint16_t olen = 0;
    uint16_t rlen = 0;
    uint8_t served = 0xAAu;
    long early_acc0;
    long ready_acc0;

    fill_data(data, 256u, 33u);
    /* SHA-256 on 256 B has 1024 worker-execution cycles.  A direct
     * submit->demand at delta < exec_cycles must remain not_ready. */
    wpc_init(&early);
    CHECK(wpc_bind_content(&early, 0x5101u, data, 256u) == WPC_OK,
          "ready-boundary bind early");
    train_same_block(&early, 0x0610u, 0x5101u, 256u);
    CHECK(wpc_submit(&early, WPU_GH20_OP_CRC32, 0x0610u, 0x5101u,
                     256u, 10u) == WPC_OK, "ready-boundary early submit");
    CHECK(early.stats.prepared == 1u, "ready-boundary early prep");
    early_acc0 = early.gh20.st.accepted;
    CHECK(wpc_demand(&early, WPU_GH20_OP_SHA256, 0x0610u, 0x5101u,
                     256u, 1013u, out, &olen, &served) == WPC_OK,
          "ready-boundary early demand");
    CHECK(served == 0u && olen == 32u && early.stats.not_ready == 1u &&
          early.stats.recomputed == 1u && early.stats.served == 0u &&
          early.stats.wasted_prep >= 1u &&
          early.stats.predictor_disagreements == 0u &&
          early.gh20.st.accepted == early_acc0,
          "ready-boundary early stats");
    CHECK(reactive_digest(data, 256u, WPU_GH20_OP_SHA256, 0x0610u,
                          0x5101u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen),
          "ready-boundary early bytes");

    /* A direct submit->demand with delta >= exec_cycles must apply the
     * demand delta to readiness and serve the prepared bytes. */
    wpc_init(&ready);
    CHECK(wpc_bind_content(&ready, 0x5101u, data, 256u) == WPC_OK,
          "ready-boundary bind ready");
    train_same_block(&ready, 0x0610u, 0x5101u, 256u);
    CHECK(wpc_submit(&ready, WPU_GH20_OP_CRC32, 0x0610u, 0x5101u,
                     256u, 10u) == WPC_OK, "ready-boundary ready submit");
    CHECK(ready.stats.prepared == 1u, "ready-boundary ready prep");
    ready_acc0 = ready.gh20.st.accepted;
    CHECK(wpc_demand(&ready, WPU_GH20_OP_SHA256, 0x0610u, 0x5101u,
                     256u, 1024u, out, &olen, &served) == WPC_OK,
          "ready-boundary ready demand");
    CHECK(served == 1u && olen == 32u && ready.stats.not_ready == 0u &&
          ready.stats.recomputed == 0u && ready.stats.served == 1u &&
          ready.stats.wasted_prep == 0u &&
          ready.stats.predictor_disagreements == 0u &&
          ready.gh20.st.accepted - ready_acc0 == 1,
          "ready-boundary ready stats");
    CHECK(reactive_digest(data, 256u, WPU_GH20_OP_SHA256, 0x0610u,
                          0x5101u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen),
          "ready-boundary ready bytes");
}

static void test_validation_contract_parity(void)
{
    static uint8_t data[256];
    static uint8_t out[WPC_MAX_RESULT];
    static uint8_t ref[WPC_MAX_RESULT];
    static wpu_predict_chain_t len_ctx;
    static wpu_predict_chain_t gen_ctx;
    wpc_content_t *ct;
    uint16_t olen = 0;
    uint16_t rlen = 0;
    uint8_t served = 0xAAu;
    long ref_gen;
    int si;

    fill_data(data, 256u, 61u);
    /* A corrupted prepared result length must be rejected before the
     * memcpy, even when the ticket is ready at demand_t. */
    wpc_init(&len_ctx);
    CHECK(wpc_bind_content(&len_ctx, 0x5201u, data, 256u) == WPC_OK,
          "parity bind len");
    train_same_block(&len_ctx, 0x0620u, 0x5201u, 256u);
    CHECK(wpc_submit(&len_ctx, WPU_GH20_OP_CRC32, 0x0620u, 0x5201u,
                     256u, 10u) == WPC_OK, "parity len submit");
    si = find_used_spec(&len_ctx);
    CHECK(si >= 0 && len_ctx.specs[si].result_len == 32u,
          "parity len prepared");
    if (si >= 0) {
        len_ctx.specs[si].result_len = 8u;
    }
    CHECK(wpc_demand(&len_ctx, WPU_GH20_OP_SHA256, 0x0620u, 0x5201u,
                     256u, 1024u, out, &olen, &served) == WPC_OK,
          "parity len demand");
    CHECK(served == 0u && olen == 32u &&
          len_ctx.stats.identity_misses == 1u &&
          len_ctx.stats.not_ready == 0u &&
          len_ctx.stats.stale_rejects == 0u &&
          len_ctx.stats.recomputed == 1u &&
          len_ctx.stats.served == 0u &&
          len_ctx.stats.predictor_disagreements == 0u,
          "parity len rejects");
    CHECK(reactive_digest(data, 256u, WPU_GH20_OP_SHA256, 0x0620u,
                          0x5201u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen), "parity len bytes");

    /* If the live predictor generation advances without updating the
     * content mirror, demand validation must fail closed as stale. */
    fill_data(data, 256u, 62u);
    wpc_init(&gen_ctx);
    CHECK(wpc_bind_content(&gen_ctx, 0x5202u, data, 256u) == WPC_OK,
          "parity bind gen");
    ct = find_content(&gen_ctx, 0x5202u);
    CHECK(ct != NULL && ct->pool_id >= 0, "parity content mirror");
    train_same_block(&gen_ctx, 0x0630u, 0x5202u, 256u);
    ref_gen = gen_ctx.gh20.st.ref_generation;
    CHECK(wpc_submit(&gen_ctx, WPU_GH20_OP_CRC32, 0x0630u, 0x5202u,
                     256u, 2000u) == WPC_OK, "parity gen submit");
    CHECK(gen_ctx.stats.prepared == 1u, "parity gen prepared");
    if (ct != NULL && ct->pool_id >= 0) {
        gen_ctx.gh20.st.gen[ct->pool_id]++;
    }
    CHECK(wpc_demand(&gen_ctx, WPU_GH20_OP_SHA256, 0x0630u, 0x5202u,
                     256u, 10u, out, &olen, &served) == WPC_OK,
          "parity gen demand");
    CHECK(served == 0u && olen == 32u &&
          gen_ctx.stats.stale_rejects == 1u &&
          gen_ctx.stats.not_ready == 0u &&
          gen_ctx.stats.recomputed == 1u &&
          gen_ctx.stats.served == 0u &&
          gen_ctx.stats.predictor_disagreements == 0u,
          "parity live gen rejects");
    CHECK(gen_ctx.gh20.st.ref_generation - ref_gen == 1,
          "parity live gen GH20 ref");
    CHECK(reactive_digest(data, 256u, WPU_GH20_OP_SHA256, 0x0630u,
                          0x5202u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen), "parity gen bytes");
}

static void test_prep_failure_does_not_start_ticket(void)
{
    static uint8_t data_a[128];
    static uint8_t data_b[128];
    static uint8_t out[WPC_MAX_RESULT];
    static uint8_t ref[WPC_MAX_RESULT];
    static wpu_predict_chain_t c;
    wpc_content_t *ctb;
    const uint8_t *saved;
    uint16_t olen = 0;
    uint16_t rlen = 0;
    uint8_t served = 0xAAu;
    int found = 0;
    int r;
    int i;

    fill_data(data_a, 128u, 71u);
    fill_data(data_b, 128u, 72u);
    wpc_init(&c);
    CHECK(wpc_bind_content(&c, 0x5301u, data_a, 128u) == WPC_OK,
          "prep fail bind A");
    CHECK(wpc_bind_content(&c, 0x5302u, data_b, 128u) == WPC_OK,
          "prep fail bind B");
    ctb = find_content(&c, 0x5302u);
    CHECK(ctb != NULL, "prep fail content B");
    wpc_set_prime(&c, 0);
    for (r = 0; r < 3; r++) {
        CHECK(wpc_submit(&c, WPU_GH20_OP_CRC32, 0x0C00u, 0x5301u,
                         128u, 3000u) == WPC_OK, "prep fail train A");
        CHECK(wpc_submit(&c, WPU_GH20_OP_SHA256, 0x0C10u, 0x5302u,
                         128u, 3000u) == WPC_OK, "prep fail train B");
    }
    wpc_flush(&c);
    wpc_set_prime(&c, 0);
    wpc_reset_stats(&c);
    if (ctb != NULL) {
        saved = ctb->data;
        ctb->data = NULL; /* make the real backend preparation fail */
    } else {
        saved = data_b;
    }
    CHECK(wpc_submit(&c, WPU_GH20_OP_CRC32, 0x0C00u, 0x5301u,
                     128u, 2000u) == WPC_OK, "prep fail measured submit");
    for (i = 0; i < c.gh20.st.npending; i++) {
        if (!c.gh20.st.pending[i].rejected &&
            c.gh20.st.pending[i].svc == WP_SVC_SHA256) {
            found = 1;
            CHECK(c.gh20.st.pending[i].has_start == 0u,
                  "prep failure leaves ticket unstarted");
        }
    }
    CHECK(found == 1, "prep failure predicted B ticket");
    CHECK(c.stats.prepared == 0u && c.stats.prep_runs == 0u &&
          c.stats.early_starts == 0u, "prep failure publishes nothing");
    if (ctb != NULL) {
        ctb->data = saved;
    }
    CHECK(wpc_demand(&c, WPU_GH20_OP_SHA256, 0x0C10u, 0x5302u,
                     128u, 1000u, out, &olen, &served) == WPC_OK,
          "prep failure demand");
    CHECK(served == 0u && olen == 32u &&
          c.stats.prep_missing == 1u && c.stats.recomputed == 1u &&
          c.stats.served == 0u &&
          c.stats.predictor_disagreements == 0u,
          "prep failure fallback stats");
    CHECK(reactive_digest(data_b, 128u, WPU_GH20_OP_SHA256, 0x0C10u,
                          0x5302u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen),
          "prep failure fallback bytes");
}

static void test_size_overflow_rejected(void)
{
    static uint8_t big[32768];
    static uint8_t out[WPC_MAX_RESULT];
    static wpu_predict_chain_t c;
    uint16_t olen = 0;
    uint8_t served = 0xAAu;

    fill_data(big, 32768u, 81u);
    wpc_init(&c);
    CHECK(wpc_bind_content(&c, 0x5401u, big, 32768u) == WPC_OK,
          "size bind 32768");
    CHECK(wpc_submit(&c, WPU_GH20_OP_CRC32, 0x0D00u, 0x5401u,
                     32768u, 1000u) == WPC_ERR_SIZE,
          "submit rejects >INT16_MAX");
    CHECK(c.gh20.st.specs == 0 && c.gh20.st.npending == 0,
          "submit size reject before predictor");
    CHECK(wpc_submit(&c, WPU_GH20_OP_CRC32, 0x0D00u, 0x5401u,
                     32767u, 1000u) == WPC_OK,
          "submit accepts INT16_MAX");
    CHECK(wpc_demand(&c, WPU_GH20_OP_CRC32, 0x0D00u, 0x5401u,
                     32768u, 1000u, out, &olen, &served) == WPC_ERR_SIZE,
          "demand rejects >INT16_MAX");
    CHECK(served == 0u && olen == 0u && c.stats.no_content == 1u &&
          c.gh20.st.demands == 0, "demand size reject before predictor");
}

static void test_flush_and_unsupported(void)
{
    static wpu_predict_chain_t c;
    static uint8_t data[256];
    static uint8_t out[WPC_MAX_RESULT];
    static uint8_t ref[WPC_MAX_RESULT];
    uint16_t olen = 0;
    uint16_t rlen = 0;
    uint8_t served = 0xAAu;

    fill_data(data, 256u, 41u);
    wpc_init(&c);
    CHECK(wpc_bind_content(&c, 0x6001u, data, 256u) == WPC_OK,
          "flush bind");
    train_same_block(&c, 0x0700u, 0x6001u, 256u);
    CHECK(wpc_submit(&c, WPU_GH20_OP_CRC32, 0x0700u, 0x6001u, 256u,
                     2000u) == WPC_OK, "flush submit");
    CHECK(c.stats.prepared == 1u, "flush prep exists");
    wpc_flush(&c);
    CHECK(c.stats.wasted_prep >= 1u && c.gh20.st.npending == 0,
          "flush clears prep and ticket");
    CHECK(wpc_demand(&c, WPU_GH20_OP_SHA256, 0x0700u, 0x6001u, 256u, 1000u,
                     out, &olen, &served) == WPC_OK, "flush demand");
    CHECK(served == 0u && olen == 32u &&
          reactive_digest(data, 256u, WPU_GH20_OP_SHA256, 0x0700u,
                          0x6001u, ref, &rlen) == 0 &&
          digest_matches(out, olen, ref, rlen), "flush recomputed bytes");
    CHECK(c.stats.identity_misses >= 1u &&
          c.stats.predictor_disagreements == 0u, "flush fail closed");
    emit_oracle("flush-sha256", WPU_GH20_OP_SHA256, 256u, 41u, out, olen);

    {
        static wpu_predict_chain_t u;
        static uint8_t ubuf[128];
        fill_data(ubuf, 128u, 51u);
        wpc_init(&u);
        CHECK(wpc_bind_content(&u, 0x7001u, ubuf, 128u) == WPC_OK,
              "unsupported bind");
        CHECK(wpc_submit(&u, WPU_GH20_OP_COPY, 0x0800u, 0x7001u, 128u,
                         1000u) == WPC_OK, "copy submit accepted by GH20");
        CHECK(wpc_demand(&u, WPU_GH20_OP_COPY, 0x0800u, 0x7001u, 128u, 1000u,
                         out, &olen, &served) == WPC_ERR_UNSUPPORTED,
              "copy demand fails closed");
        CHECK(u.stats.unsupported == 1u && u.stats.recomputed == 0u &&
              u.gh20.demands == 0, "copy leaves predictor demands untouched");
        CHECK(wpc_demand(&u, WPU_GH20_OP_CRC32, 0x0800u, 0x7002u, 128u,
                         1000u, out, &olen, &served) == WPC_ERR_NO_CONTENT,
              "missing content rejected");
        CHECK(wpc_demand(&u, WPU_GH20_OP_CRC32, 0x0800u, 0x7001u, 129u,
                         1000u, out, &olen, &served) == WPC_ERR_SIZE,
              "oversize request rejected");
        CHECK(u.stats.no_content == 2u && u.stats.predictor_disagreements == 0u,
              "argument rejection stats");
    }
}

int main(void)
{
    test_known_vectors();
    test_streaming_matrix();
    test_chain_serving();
    test_stale_generation();
    test_owner_poison();
    test_identity_and_size_miss();
    test_not_ready();
    test_direct_demand_readiness_boundary();
    test_validation_contract_parity();
    test_prep_failure_does_not_start_ticket();
    test_size_overflow_rejected();
    test_flush_and_unsupported();
    printf("FOOTPRINT chain=%zu gh20=%zu fast=%zu contents=%zu specs=%zu\n",
           sizeof(wpu_predict_chain_t), sizeof(wpu_gh20_t),
           sizeof(wpu_a2pico2_slot1_fast_t), sizeof(wpc_content_t),
           sizeof(wpc_spec_result_t));
    printf("A2-3867 service-chain tests: %d checks, %d failures\n",
           checks, failures);
    return failures == 0 ? 0 : 1;
}
