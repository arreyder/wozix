/*
 * test_wpu_e2e_fuzz.c — deterministic adversarial coherence fuzzing for
 * the A2FPGA observer -> RP2350 worker bridge (A2-1667).
 *
 * Runs >=10,000 seeded sequences mixing sequential/strided reads,
 * arbitrary watched and unwatched writes, $C073 RamWorks bank switches,
 * IRQ vector fetches and MMIO resets, with random demands after each
 * sequence. Every served digest is compared against a digest of the
 * CURRENT memory; `serve_mismatches` must stay 0 (no stale serve under
 * any interleaving). Fully deterministic: same seed -> same summary.
 */
#include <stdio.h>
#include <string.h>

#include "wpu_e2e_bridge.h"

#define SEQUENCES 12000u
#define BANKS 4u
#define MEM_LEN 0x10000u
#define SEED 0xA21667u

static uint8_t mem[BANKS * MEM_LEN];
static wpu_e2e_bridge_t br;
static uint32_t rng_state = SEED;
static uint32_t events_fed;
static uint32_t demands;
static uint32_t hits;
static uint32_t misses;
static uint32_t verify_fails;
static uint32_t digest_hash = 0x811CD9C5u;

static uint32_t rnd(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static void fill_mem(void)
{
    uint32_t i;
    for (i = 0u; i < sizeof(mem); i++) {
        mem[i] = (uint8_t)(0x20u + (uint8_t)(i * 13u) + (uint8_t)(i >> 7));
    }
}

static void feed(uint16_t addr, uint8_t data, uint8_t flags)
{
    a2f_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.delta_cycles = 1u + (rnd() & 7u);
    ev.address = addr;
    ev.data = data;
    ev.flags = flags;
    wpu_e2e_bridge_trace(&br, &ev);
    events_fed++;
}

static int digest_eq(const wpu_pred_digest_t *a, const wpu_pred_digest_t *b)
{
    return a->crc32_local == b->crc32_local && a->fnv1a == b->fnv1a &&
           a->mul32 == b->mul32;
}

int main(void)
{
    static const uint16_t bases[] = { 0x2000u, 0x4000u, 0x6000u };
    static const uint16_t lens[] = { 512u, 1024u, 2048u, 4096u };
    uint32_t seq;
    uint32_t total_mismatch = 0u;

    fill_mem();
    for (seq = 0u; seq < SEQUENCES; seq++) {
        uint16_t base = bases[rnd() % 3u];
        uint16_t wlen = lens[rnd() % 4u];
        uint32_t n = 8u + (rnd() % 64u);
        uint32_t i;
        uint8_t bank = 0u;
        uint16_t scan_ptr = base;

        if (wpu_e2e_bridge_init(&br, mem, MEM_LEN, base, wlen) != 0) {
            printf("FAIL: bridge init seq %lu\n", (unsigned long)seq);
            return 1;
        }
        /* start at a random bank */
        bank = (uint8_t)(rnd() & (WPU_PRED_MAX_BANKS - 1u));
        {
            a2f_event_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.address = WPU_PRED_C073_ADDR;
            ev.data = bank;
            ev.flags = A2F_FLAG_WRITE;
            wpu_e2e_bridge_trace(&br, &ev);
            events_fed++;
        }

        for (i = 0u; i < n; i++) {
            uint32_t kind = rnd() % 100u;
            if (kind < 55u) {
                /* sustained sequential reads (with occasional jumps) so
                 * the classifier really speculates */
                uint8_t v = mem[(size_t)bank * MEM_LEN + scan_ptr];
                feed(scan_ptr, v, 0u);
                scan_ptr++;
                if (scan_ptr >= (uint16_t)(base + wlen) ||
                    (rnd() % 24u) == 0u) {
                    scan_ptr = (uint16_t)(base + (rnd() % (wlen - 1u)));
                }
            } else if (kind < 70u) {
                /* watched write: invalidates */
                uint16_t a = (uint16_t)(base + (rnd() % wlen));
                uint8_t v = (uint8_t)rnd();
                feed(a, v, A2F_FLAG_WRITE);
                mem[(size_t)bank * MEM_LEN + a] = v;
            } else if (kind < 78u) {
                /* $C073 bank switch */
                bank = (uint8_t)(rnd() & (WPU_PRED_MAX_BANKS - 1u));
                feed(WPU_PRED_C073_ADDR, bank, A2F_FLAG_WRITE);
            } else if (kind < 86u) {
                /* IRQ vector fetch boundary */
                feed((rnd() & 1u) ? 0xFFFEu : 0xFFFFu, 0u, A2F_FLAG_IRQ);
            } else if (kind < 90u) {
                /* explicit MMIO reset invalidation */
                wpu_e2e_bridge_invalidate(&br, WPU_PRED_INV_RESET);
            } else {
                /* unwatched traffic: must not perturb coherence */
                uint16_t a = (uint16_t)(rnd() % 0x1000u);
                feed(a, (uint8_t)rnd(), (rnd() & 1u) ? A2F_FLAG_WRITE : 0u);
            }
            if ((rnd() & 31u) == 0u) {
                wpu_e2e_bridge_worker(&br, 4u);
            }
        }
        /* clean scan phase: bank 0, sustained stride-1 reads, no writes.
         * This is the realistic "quiet scan" where speculation pays off;
         * the random phase above already exercised invalidation. */
        {
            a2f_event_t ev;
            uint16_t nscan = (wlen < 1024u) ? wlen : 1024u;
            memset(&ev, 0, sizeof(ev));
            ev.address = WPU_PRED_C073_ADDR;
            ev.data = 0u;
            ev.flags = A2F_FLAG_WRITE;
            wpu_e2e_bridge_trace(&br, &ev);
            events_fed++;
            bank = 0u;
            for (i = 0u; i < nscan; i++) {
                uint16_t a = (uint16_t)(base + i);
                feed(a, mem[(size_t)bank * MEM_LEN + a], 0u);
            }
            wpu_e2e_bridge_worker(&br, 8u);
        }

        /* random demands after the sequence */
        {
            uint32_t nd = 1u + (rnd() % 3u);
            uint32_t d;
            for (d = 0u; d < nd; d++) {
                uint16_t a;
                uint16_t len = 512u;
                if (d == 0u) {
                    a = base;                /* first block: miss */
                } else if (d == 1u && wlen >= 1024u) {
                    a = (uint16_t)(base + 512u); /* enqueued: hit */
                } else {
                    a = (uint16_t)(base + ((rnd() % (wlen / 512u)) * 512u));
                }
                uint8_t db = (uint8_t)(rnd() & (WPU_PRED_MAX_BANKS - 1u));
                wpu_pred_digest_t out;
                wpu_pred_digest_t want;
                uint8_t served = 0u;
                int r;
                if ((uint32_t)a + len > base + wlen) {
                    len = (uint16_t)(base + wlen - a);
                }
                r = wpu_e2e_bridge_demand(&br, a, len, db, &out, &served);
                if (r < 0) {
                    continue;
                }
                demands++;
                if (r == 1) {
                    hits++;
                } else {
                    misses++;
                }
                wpu_pred_digest_sw(mem + (size_t)db * MEM_LEN + a, len, &want);
                if (!digest_eq(&out, &want)) {
                    verify_fails++;
                    printf("FAIL: stale digest seq %lu addr %04X db %u\n",
                           (unsigned long)seq, a, db);
                }
                digest_hash = (digest_hash ^ out.crc32_local) * 16777619u;
            }
        }
        total_mismatch += br.stats.serve_mismatches;
    }

    printf("fuzz: sequences=%lu events=%lu demands=%lu hits=%lu misses=%lu "
           "serve_mismatches=%lu verify_fails=%lu digest_hash=%08lX\n",
           (unsigned long)SEQUENCES, (unsigned long)events_fed,
           (unsigned long)demands, (unsigned long)hits,
           (unsigned long)misses, (unsigned long)total_mismatch,
           (unsigned long)verify_fails, (unsigned long)digest_hash);
    if (total_mismatch != 0u || verify_fails != 0u) {
        printf("FAIL\n");
        return 1;
    }
    printf("PASS\n");
    return 0;
}
