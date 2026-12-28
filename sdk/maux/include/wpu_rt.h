/* A2-3984: Wozix SDK Slot-1 dynamic WPU runtime client (RFC #125 v1.0,
 * docs/architecture/wpu-dynamic-runtime-abi.md section 3.8).
 *
 * Userland-only, 0 kernel bytes, 0 firmware changes. Drives the live
 * Slot-1 fast plane ($C090-$C09F) runtime opcodes 0x10..0x1A:
 *   - read-only discovery gate (ID0/ID1/SLOT/CAPS bit5; ZERO register
 *     writes and no lease creation when unsupported/old/stock/disabled);
 *   - whole-plane fd-held lease /var/run/wpu-stream.lck shared with
 *     wpu_slot1_stream.c (O_EXCL + .rlk reclaim lock, PID readback,
 *     dead/empty/stale-self reclaim, fork guard, crash recovery);
 *   - always CTRL.RESET on acquisition, then INFO selectors 0..13
 *     validated fail-closed (signature WPRT, ABI major 1, required
 *     STREAM_EXEC|CANCEL features, limits);
 *   - RT_LOAD_BEGIN/CHUNK/END/ABORT, RT_EXEC one-shot,
 *     RT_EXEC_BEGIN/CHUNK/END streaming, RT_CANCEL, RT_UNLOAD;
 *   - bounded deterministic STATUS poll budgets, timeout -> CTRL.RESET
 *     + lease release + SW fail-closed, cancellation preserving modules;
 *   - WOZIX_OFFLOAD_TRACE=1 route/reason reporting (no normal output
 *     byte changes) and a clean fallback wrapper contract.
 *
 * All device-facing functions return WPU_OFFLOAD_* status values:
 *   WPU_OFFLOAD_OK           runtime command completed
 *   WPU_OFFLOAD_SW           no card / old firmware / offload disabled /
 *                            context not on device / INFO mismatch
 *   WPU_OFFLOAD_CONTENTION   in-process gate or live lease owner
 *   WPU_OFFLOAD_TIMEOUT      guest poll budget exhausted (RESET+release)
 *   WPU_OFFLOAD_ERROR        device ERR (verify/fuel/bounds/trap/cap/...),
 *                            protocol violation, or caller argument error
 * Additional detail is kept in ctx->last_rt_err / ctx->last_detail /
 * ctx->reason (and ctx->last_result for chunk results).
 *
 * Software fallback contract: open() and every operation fail closed with
 * a WPU_OFFLOAD_* status and never require accelerator support at load
 * time. Callers run their native 65C02 routine on any non-OK status, or
 * use wpu_rt_run_stream_fallback(), which opens/closes the runtime context
 * itself and reruns the caller's native routine from the logical input
 * start on SW/CONTENTION/TIMEOUT/ERROR, so a stock //e always succeeds.
 */
#ifndef _MAUX_WPU_RT_H
#define _MAUX_WPU_RT_H

#include <stddef.h>
#include <stdint.h>
#include <wpu.h>

#define WPU_RT_ABI_MAJOR 1u
#define WPU_RT_ABI_MINOR 0u
#define WPU_RT_ABI_VERSION 0x00000100UL
#define WPU_RT_POLL_LIMIT_MAX 0x7FFFFFFFUL
#define WPU_RT_POLL_MIN 4096UL
#define WPU_RT_WORKER_QUANTUM 64u

/* Route / reason reporting (WOZIX_OFFLOAD_TRACE=1). */
#define WPU_RT_ROUTE_SW    0
#define WPU_RT_ROUTE_SLOT1 1

#define WPU_RT_REASON_NONE            0
#define WPU_RT_REASON_NO_OFFLOAD      1
#define WPU_RT_REASON_NO_CARD         2
#define WPU_RT_REASON_OLD_FIRMWARE    3
#define WPU_RT_REASON_CONTENTION      4
#define WPU_RT_REASON_INFO_MISMATCH   5
#define WPU_RT_REASON_TIMEOUT         6
#define WPU_RT_REASON_VERIFY_FAIL     7
#define WPU_RT_REASON_FUEL            8
#define WPU_RT_REASON_BOUNDS          9
#define WPU_RT_REASON_TRAP            10
#define WPU_RT_REASON_CAP             11
#define WPU_RT_REASON_CANCELLED       12
#define WPU_RT_REASON_PROTOCOL        13
#define WPU_RT_REASON_FORKED          14
#define WPU_RT_REASON_OUTPUT          15
#define WPU_RT_REASON_MODULE_INVALID  16
#define WPU_RT_REASON_LEASE_ERROR     17

/* Register / protocol constants (fast plane, offsets from $C090). */
#define WPU_RT_REG_ID0    0x0u
#define WPU_RT_REG_ID1    0x1u
#define WPU_RT_REG_SLOT   0x2u
#define WPU_RT_REG_CAPS   0x3u
#define WPU_RT_REG_STATUS 0x4u
#define WPU_RT_REG_CTRL   0x5u
#define WPU_RT_REG_FIFO   0x6u
#define WPU_RT_REG_OP     0x7u
#define WPU_RT_REG_LENLO  0x8u
#define WPU_RT_REG_LENHI  0x9u
#define WPU_RT_REG_RES0   0xAu
#define WPU_RT_REG_OUTLEN 0xEu

#define WPU_RT_CAP_RUNTIME 0x20u
#define WPU_RT_STATUS_DONE 0x80u
#define WPU_RT_STATUS_BUSY 0x40u
#define WPU_RT_STATUS_ERR  0x20u
#define WPU_RT_STATUS_CODE_MASK 0x1Fu
#define WPU_RT_CTRL_START  0x80u
#define WPU_RT_CTRL_CANCEL 0x04u
#define WPU_RT_CTRL_CLEAR  0x02u
#define WPU_RT_CTRL_RESET  0x01u

#define WPU_RT_OP_INFO        0x10u
#define WPU_RT_OP_LOAD_BEGIN  0x11u
#define WPU_RT_OP_LOAD_CHUNK  0x12u
#define WPU_RT_OP_LOAD_END    0x13u
#define WPU_RT_OP_LOAD_ABORT  0x14u
#define WPU_RT_OP_EXEC        0x15u
#define WPU_RT_OP_EXEC_BEGIN  0x16u
#define WPU_RT_OP_EXEC_CHUNK  0x17u
#define WPU_RT_OP_EXEC_END    0x18u
#define WPU_RT_OP_CANCEL      0x19u
#define WPU_RT_OP_UNLOAD      0x1Au

#ifndef WPU_RT_HOST_H
/* Frozen ABI v1.0 constants and codes (mirrors firmware/wpu-runtime/
 * include/wpu_rt_host.h; skipped when that host header is included first
 * in host tests to avoid duplicate enum identifiers). */
#define WPU_S1F_CAP_RUNTIME 0x20u
#define WPU_S1F_CAPS_RUNTIME 0x3fu
#define WPU_RT_SIGNATURE 0x54525057UL
#define WPU_RT_INFO_SELECTOR_COUNT 14u
#define WPU_RT_MAX_MODULE_BYTES 4208UL
#define WPU_RT_MAX_ARENA_BYTES 65536UL
#define WPU_RT_MAX_INSTRUCTION_BUDGET 1000000UL
#define WPU_RT_MAX_STACK_ENTRIES 256UL
#define WPU_RT_MAX_LOAD_CHUNK_BYTES 4096UL
#define WPU_RT_MAX_STREAM_CHUNK_BYTES 4096UL
#define WPU_RT_MAX_EXEC_ONESHOT_BYTES 4088UL
#define WPU_RT_MAX_OUTPUT_BYTES 4096UL
#define WPU_RT_MAX_MODULES 3UL
#define WPU_RT_STREAM_WINDOW_BYTES 4096UL
#define WPU_RT_FEATURE_STREAM_EXEC 0x01UL
#define WPU_RT_FEATURE_VARIABLE_OUTPUT 0x02UL
#define WPU_RT_FEATURE_CANCEL 0x04UL
#define WPU_RT_FEATURE_FLAGS_V1 0x07UL
#define WPU_RT_STAGE_BYTES 4096UL

enum {
    WPU_S1F_ERR_OK = 0,
    WPU_S1F_ERR_NO_OP = 1,
    WPU_S1F_ERR_LENGTH = 2,
    WPU_S1F_ERR_TOO_BIG = 3,
    WPU_S1F_ERR_OVERFLOW = 4,
    WPU_S1F_ERR_NO_STREAM = 5,
    WPU_RT_ERR_NO_MODULE = 6,
    WPU_RT_ERR_BAD_STATE = 7,
    WPU_RT_ERR_BAD_OFFSET = 8,
    WPU_RT_ERR_TRUNCATED = 9,
    WPU_RT_ERR_VERIFY = 10,
    WPU_RT_ERR_FUEL = 11,
    WPU_RT_ERR_BOUNDS = 12,
    WPU_RT_ERR_TRAP = 13,
    WPU_RT_ERR_CAP = 14,
    WPU_RT_ERR_CANCELLED = 15,
    WPU_RT_ERR_BAD_PAYLOAD = 16,
    WPU_RT_ERR_UNSUPPORTED = 17
};

enum {
    WPU_RT_INFO_SIGNATURE = 0,
    WPU_RT_INFO_ABI_VERSION = 1,
    WPU_RT_INFO_MAX_MODULE_BYTES = 2,
    WPU_RT_INFO_MAX_ARENA_BYTES = 3,
    WPU_RT_INFO_MAX_INSTRUCTION_BUDGET = 4,
    WPU_RT_INFO_MAX_STACK_ENTRIES = 5,
    WPU_RT_INFO_MAX_LOAD_CHUNK_BYTES = 6,
    WPU_RT_INFO_MAX_STREAM_CHUNK_BYTES = 7,
    WPU_RT_INFO_MAX_EXEC_ONESHOT_BYTES = 8,
    WPU_RT_INFO_MAX_OUTPUT_BYTES = 9,
    WPU_RT_INFO_MAX_MODULES = 10,
    WPU_RT_INFO_STREAM_WINDOW_BYTES = 11,
    WPU_RT_INFO_FEATURE_FLAGS = 12,
    WPU_RT_INFO_STAGE_BYTES = 13
};
#endif /* !WPU_RT_HOST_H */

/* Discovered INFO descriptor (selectors 0..13). */
typedef struct {
    uint32_t signature;
    uint32_t abi_version;
    uint32_t max_module_bytes;
    uint32_t max_arena_bytes;
    uint32_t max_instruction_budget;
    uint32_t max_stack_entries;
    uint32_t max_load_chunk_bytes;
    uint32_t max_stream_chunk_bytes;
    uint32_t max_exec_oneshot_bytes;
    uint32_t max_output_bytes;
    uint32_t max_modules;
    uint32_t stream_window_bytes;
    uint32_t feature_flags;
    uint32_t stage_bytes;
} wpu_rt_caps_t;

/* Client-side module bookkeeping (up to WPU_RT_MAX_MODULES slots; the
 * device owns the authoritative modules, this mirror only tracks fuel/
 * ceiling for validation and default poll budgets). */
typedef struct {
    uint32_t module_id;
    uint32_t fuel_budget;
    uint32_t mem_ceiling;
    uint8_t used;
} wpu_rt_mod_t;

typedef struct {
    int lease_fd;          /* fd-held whole-plane lease, -1 when none */
    int owner_pid;         /* getpid() at open (fork guard) */
    uint8_t on_device;     /* runtime link established and INFO valid */
    uint8_t failed;        /* timeout/fork child teardown */
    uint8_t route;         /* WPU_RT_ROUTE_* */
    uint8_t reason;        /* WPU_RT_REASON_* fallback/failure reason */
    uint8_t session_active;
    uint8_t evict_cursor;
    uint32_t last_rt_err;  /* RT_ERR_* / legacy code from device ERR */
    uint32_t last_detail;  /* ERR RESULT detail (WPU_ERR_* etc.) */
    uint32_t last_result;  /* latest scalar RESULT (incl. chunk result) */
    uint32_t session_module_id;
    uint32_t session_max_out_len;
    wpu_rt_caps_t caps;
    wpu_rt_mod_t mods[3];
} wpu_rt_ctx;

/* --- discovery / context --- */
/* Read-only probe: maux offload gate + ID0='W', ID1='P', SLOT=1 and
 * CAPS bit5 runtime. Never writes a register or creates a lease. */
int wpu_rt_probe(void);
/* Acquire gate+lease, always CTRL.RESET, query/validate INFO 0..13.
 * Returns WPU_OFFLOAD_OK / SW / CONTENTION / ERROR (projected). */
int wpu_rt_open(wpu_rt_ctx *ctx);
/* Owner-only: CTRL.RESET + safe lease/gate release. A forked child
 * returns immediately without touching hardware, fd, or lease path. */
void wpu_rt_close(wpu_rt_ctx *ctx);
void wpu_rt_caps(const wpu_rt_ctx *ctx, wpu_rt_caps_t *out);
const char *wpu_rt_reason_string(const wpu_rt_ctx *ctx);
const char *wpu_rt_route_string(const wpu_rt_ctx *ctx);
int wpu_rt_trace(void);                 /* WOZIX_OFFLOAD_TRACE == "1" */
void wpu_rt_trace_report(const char *tool, const wpu_rt_ctx *ctx);

/* --- module lifecycle --- */
/* Validate the wpu_mod_v1 header against discovered limits, then stage
 * LOAD_BEGIN, LOAD_CHUNK..., LOAD_END (chunk <= advertised limit). */
int wpu_rt_load(wpu_rt_ctx *ctx, const uint8_t *image, size_t len);
int wpu_rt_unload(wpu_rt_ctx *ctx, uint32_t module_id);

/* --- execution --- */
/* One-shot RT_EXEC (8-byte header + input; in_len <= max_exec_oneshot).
 * poll_budget 0 selects max(4096, 4*ceil(fuel_budget/64)); nonzero is an
 * explicit finite STATUS read cap <= WPU_RT_POLL_LIMIT_MAX. */
int wpu_rt_exec(wpu_rt_ctx *ctx, uint32_t module_id,
                const uint8_t *in, size_t in_len,
                uint8_t *out, size_t out_cap, size_t *out_len,
                uint32_t *result, uint32_t poll_budget);
int wpu_rt_exec_begin(wpu_rt_ctx *ctx, uint32_t module_id,
                      size_t max_out_len, uint32_t poll_budget);
int wpu_rt_exec_chunk(wpu_rt_ctx *ctx, const uint8_t *in, size_t len,
                      uint32_t poll_budget);
int wpu_rt_exec_end(wpu_rt_ctx *ctx, uint8_t *out, size_t out_cap,
                    size_t *out_len, uint32_t *result, uint32_t poll_budget);
/* Idle RT_CANCEL cleanup / busy CTRL.CANCEL; clears session/pending
 * output, preserves published modules. */
int wpu_rt_cancel(wpu_rt_ctx *ctx);

/* --- clean fail-closed fallback helper --- */
typedef struct {
    uint32_t module_id;
    const uint8_t *image;     /* optional: NULL = already loaded */
    size_t image_len;
    const uint8_t *input;
    size_t input_len;
    size_t chunk_size;        /* 0 = discovered max_stream_chunk_bytes */
    size_t max_out_len;
    uint8_t *out;
    size_t out_cap;
    size_t *out_len;
    uint32_t *result;
} wpu_rt_stream_job_t;

/* Run load+stream+end on an already-open ctx (device path only; returns
 * WPU_OFFLOAD_* status; does not close/unload). */
int wpu_rt_run_stream_st(wpu_rt_ctx *ctx, const wpu_rt_stream_job_t *job,
                         wpu_offload_status_t *status_out);

typedef int (*wpu_rt_native_fn)(void *user, const wpu_rt_stream_job_t *job);

/* Seamless default wrapper: opens ctx, runs the runtime stream, closes
 * ctx. On ANY non-OK path (SW/CONTENTION/TIMEOUT/ERROR) it reruns the
 * caller's native routine from the logical input start and returns the
 * native result (never fails just because no card/old/busy).
 * *status_out (optional) gets the runtime status attempted. */
int wpu_rt_run_stream_fallback(wpu_rt_ctx *ctx,
                               const wpu_rt_stream_job_t *job,
                               wpu_offload_status_t *status_out,
                               wpu_rt_native_fn native, void *user);

#ifdef WPU_RT_HOST_TEST
/* Host-test hooks (tests/host/wpu_rt_sdk_host_test.c). */
void wpu_rt_set_lease_path(const char *path);
typedef int (*wpu_rt_pid_live_fn)(int pid);
void wpu_rt_set_pid_live(wpu_rt_pid_live_fn fn);
uint8_t wpu_rts_reg_read(unsigned reg);
void wpu_rts_reg_write(unsigned reg, uint8_t val);
#endif

#endif /* _MAUX_WPU_RT_H */
