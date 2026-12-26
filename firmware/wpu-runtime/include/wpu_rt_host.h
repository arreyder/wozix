/* Host-side deterministic model of the dynamic WPU runtime ABI v1
 * (docs/architecture/wpu-dynamic-runtime-abi.md §3.4.2 streaming lifecycle)
 * used by the A2-3803 substring-count demo HOST gates and benchmarks.
 *
 * Zero dynamic allocation; the caller owns the arena buffer. This is a
 * workstation model, not the shipping RP2350 register implementation.
 */
#ifndef WPU_RT_HOST_H
#define WPU_RT_HOST_H

#include <stddef.h>
#include <stdint.h>

#include "wpu_mod.h"

/* Frozen ABI v1 constants (§3.1). */
#define WPU_S1F_CAP_RUNTIME 0x20u
#define WPU_S1F_CAPS_RUNTIME 0x3fu
#define WPU_RT_SIGNATURE 0x54525057u
#define WPU_RT_ABI_VERSION 0x00000100u
#define WPU_RT_INFO_SELECTOR_COUNT 14u
#define WPU_RT_MAX_MODULE_BYTES 4208u
#define WPU_RT_MAX_ARENA_BYTES 65536u
#define WPU_RT_MAX_INSTRUCTION_BUDGET 1000000u
#define WPU_RT_MAX_STACK_ENTRIES 256u
#define WPU_RT_MAX_LOAD_CHUNK_BYTES 4096u
#define WPU_RT_MAX_STREAM_CHUNK_BYTES 4096u
#define WPU_RT_MAX_EXEC_ONESHOT_BYTES 4088u
#define WPU_RT_MAX_OUTPUT_BYTES 4096u
#define WPU_RT_MAX_MODULES 3u
#define WPU_RT_STREAM_WINDOW_BYTES 4096u
#define WPU_RT_FEATURE_STREAM_EXEC 0x01u
#define WPU_RT_FEATURE_VARIABLE_OUTPUT 0x02u
#define WPU_RT_FEATURE_CANCEL 0x04u
#define WPU_RT_FEATURE_FLAGS_V1 0x07u
#define WPU_RT_STAGE_BYTES 4096u

/* Status/error codes (§3.2.2). */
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

/* Info selectors (§3.1.3). */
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

/* Read-only discovery gate model (§3.1.2). */
#define WPU_RT_ROUTE_SW 0
#define WPU_RT_ROUTE_RUNTIME 1
typedef struct {
    uint8_t id0;
    uint8_t id1;
    uint8_t slot;
    uint8_t caps;
    int offload_enabled; /* simulated !WOZIX_NO_OFFLOAD */
    unsigned register_writes; /* model counter: gate MUST leave 0 */
    unsigned lease_creates;   /* model counter: gate MUST leave 0 on SW */
} wpu_rt_probe_model_t;

int wpu_rt_probe_route(wpu_rt_probe_model_t *m);
uint32_t wpu_rt_host_info(uint32_t selector);

typedef struct {
    uint8_t *arena;
    size_t arena_cap;
    uint8_t image[WPU_RT_MAX_MODULE_BYTES];
    uint32_t image_len;
    wpu_header_t hdr;
    int loaded;
    uint32_t reset_gen;

    int session_active;
    uint32_t session_seq;
    uint32_t session_module_id;
    uint32_t max_out_len;
    uint32_t fuel_left;
    uint32_t total_in;
    uint32_t chunk_count;
    uint64_t session_steps;
    uint32_t session_result;
    uint32_t last_vm_steps;

    uint32_t result;
    uint32_t last_err;
    uint32_t last_detail;

    uint8_t out_buf[WPU_RT_MAX_OUTPUT_BYTES];
    uint32_t out_len;
    uint32_t out_pos;
    int has_output;
} wpu_rt_host_t;

void wpu_rt_host_init(wpu_rt_host_t *c, uint8_t *arena, size_t arena_cap);
int wpu_rt_host_load(wpu_rt_host_t *c, const uint8_t *image, size_t len);
int wpu_rt_host_unload(wpu_rt_host_t *c, uint32_t module_id);
int wpu_rt_host_reset(wpu_rt_host_t *c);
int wpu_rt_host_cancel(wpu_rt_host_t *c);

int wpu_rt_host_exec_oneshot(wpu_rt_host_t *c, uint32_t module_id,
                             const uint8_t *in, size_t in_len,
                             uint32_t max_out_len);
int wpu_rt_host_exec_begin(wpu_rt_host_t *c, uint32_t module_id,
                           uint32_t max_out_len);
int wpu_rt_host_exec_chunk(wpu_rt_host_t *c, const uint8_t *in, size_t len);
int wpu_rt_host_exec_end(wpu_rt_host_t *c);

/* FIFO output drain: returns next output byte or 0 when none/exhausted.
 * Reading more than OUT_LEN returns 0; pending output persists until
 * invalidated by a new EXEC/EXEC_BEGIN/CANCEL/UNLOAD/reset. */
uint8_t wpu_rt_host_fifo_read(wpu_rt_host_t *c);

#endif /* WPU_RT_HOST_H */
