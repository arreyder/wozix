/* A2-4166 (gh#76): shared workload constants for the CoGS concurrency
 * benchmark (HOST simulation + 65C02 LLVM-MOS size fixtures).
 *
 * All three variants use the same 4 KiB binary response, 128-byte CoGS
 * DATA chunks, request frame, control command/response bytes and -Oz
 * guest compiler flags. Only the client scheduling structure differs. */
#ifndef A2_4166_BENCH_PROTOCOL_H
#define A2_4166_BENCH_PROTOCOL_H

#include <stdint.h>

#define BENCH_PAYLOAD_BYTES 4096u
#define BENCH_CHUNK_BYTES 128u
#define BENCH_NCHUNKS (BENCH_PAYLOAD_BYTES / BENCH_CHUNK_BYTES)
#define BENCH_REQ_LEN 8u /* "GET 4096" */
#define BENCH_MAX_CMDS 12u
#define BENCH_MAX_TICKS 2000u
#define BENCH_TRIALS 5u

#define BENCH_VARIANT_SYNC 0u
#define BENCH_VARIANT_EVENT 1u
#define BENCH_VARIANT_FIBER 2u
#define BENCH_VARIANT_COUNT 3u

#define BENCH_SCEN_NO_LOAD 0u
#define BENCH_SCEN_SINGLE 1u
#define BENCH_SCEN_SLOW 2u
#define BENCH_SCEN_PARTIAL 3u
#define BENCH_SCEN_BACKPRESSURE 4u
#define BENCH_SCEN_DISCONNECT 5u
#define BENCH_SCEN_TIMEOUT 6u
#define BENCH_SCEN_RESET 7u
#define BENCH_SCEN_CONCURRENT 8u
#define BENCH_SCEN_COUNT 9u

#define BENCH_CTL_FD 3u

/* Deterministic binary response byte (no libc needed on the 65C02). */
static inline uint8_t bench_payload_byte(unsigned i)
{
    unsigned v = (i * 29u + 7u) ^ (i >> 8) ^ ((i * 3u) >> 3) ^ (i >> 4);
    return (uint8_t)(v & 0xFFu);
}

static inline unsigned bench_payload_checksum(const uint8_t *p, unsigned n)
{
    unsigned i, h = 0x9E37u;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h = (unsigned)((h * 167u + 13u) & 0xFFFFu);
    }
    return h;
}

/* Fixed 4-byte interactive control frames: "C%02u\n" -> "R%02u\n". */
static inline void bench_cmd_bytes(unsigned seq, uint8_t out[4])
{
    out[0] = (uint8_t)'C';
    out[1] = (uint8_t)('0' + (seq / 10u) % 10u);
    out[2] = (uint8_t)('0' + seq % 10u);
    out[3] = (uint8_t)'\n';
}

static inline void bench_resp_bytes(unsigned seq, uint8_t out[4])
{
    out[0] = (uint8_t)'R';
    out[1] = (uint8_t)('0' + (seq / 10u) % 10u);
    out[2] = (uint8_t)('0' + seq % 10u);
    out[3] = (uint8_t)'\n';
}

/* Host scenario configuration (identical for all 3 variants). */
struct bench_scenario_cfg {
    const char *name;
    const char *fault_kind; /* none/timeout/disconnect/reset */
    int no_transfer;
    unsigned first_chunk_delay;
    unsigned chunk_delay;
    unsigned split_pieces; /* 1 = whole 128 B chunk, 4 = partial events */
    unsigned req_write_quantum;
    unsigned timeout_ticks;
    int disconnect_at_chunk;
    int reset_at_chunk;
    int stall_after_chunks;
    unsigned n_controls;
    unsigned ctl_first_tick;
    unsigned ctl_step_ticks;
    unsigned ctl_read_budget;
    unsigned ctl_write_budget;
    unsigned ctl_rx_cap;
    unsigned ctl_tx_cap;
    unsigned ctl_tx_drain_per_tick;
    unsigned recovery_bound_ticks;
};

static inline const struct bench_scenario_cfg *bench_scenario_cfg(unsigned s)
{
    static const struct bench_scenario_cfg cfgs[BENCH_SCEN_COUNT] = {
        /* no_load_control: interactive control only, no CoGS transfer. */
        {"no_load_control", "none", 1, 1, 1, 1, 64, 200, -1, -1, -1,
         8, 2, 3, 8, 64, 64, 64, 64, 20},
        /* single_transfer_baseline: transfer only, no interactive load. */
        {"single_transfer_baseline", "none", 0, 1, 1, 1, 64, 200, -1, -1, -1,
         0, 0, 0, 64, 64, 64, 64, 64, 40},
        /* slow_peer: 4 ticks between 128 B chunks (~1.9 KB/s simulated). */
        {"slow_peer", "none", 0, 1, 4, 1, 64, 400, -1, -1, -1,
         10, 4, 12, 64, 64, 64, 64, 64, 80},
        /* partial_reads_writes: 4 small DATA fragments per chunk + tiny
         * host/card request upload + 2-byte control read/write budgets. */
        {"partial_reads_writes", "none", 0, 1, 1, 4, 2, 400, -1, -1, -1,
         10, 3, 12, 2, 2, 64, 64, 64, 80},
        /* backpressure: small control RX/TX FIFOs drain 1 B/tick and
         * write calls accept at most 2 B, forcing partial accepts/EAGAIN. */
        {"backpressure", "none", 0, 1, 1, 1, 3, 300, -1, -1, -1,
         8, 2, 6, 8, 2, 5, 2, 1, 80},
        /* unexpected_disconnect: error event after 8 chunks (1 KiB). */
        {"unexpected_disconnect", "disconnect", 0, 1, 1, 1, 8, 200, 8, -1, -1,
         6, 2, 3, 8, 64, 64, 64, 64, 20},
        /* request_timeout: 4 chunks then peer stalls; 40-tick deadline. */
        {"request_timeout", "timeout", 0, 1, 1, 1, 8, 40, -1, -1, 4,
         7, 2, 6, 8, 64, 64, 64, 64, 60},
        /* simulated_device_reset: recv error after 8 chunks; one reset +
         * full retry must complete byte-exact. */
        {"simulated_device_reset", "reset", 0, 1, 1, 1, 4, 300, -1, 8, -1,
         10, 3, 8, 8, 64, 64, 64, 64, 120},
        /* concurrent_control: normal transfer + 10 control commands. */
        {"concurrent_control", "none", 0, 1, 1, 1, 64, 300, -1, -1, -1,
         10, 2, 3, 64, 64, 64, 64, 64, 60},
    };
    return &cfgs[s];
}

#endif
