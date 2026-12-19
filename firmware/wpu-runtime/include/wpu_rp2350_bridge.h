/* wpu_rp2350_bridge.h — RP2350 wire-to-runtime offload bridge (clean-room).
 *
 * Bridges the `firmware/wpu-rp2350` wire/register ABI (CRC-16/CCITT-FALSE
 * frames over bounded SPSC rings, structs shared via wpu_bsp.h) to the
 * `wpu_mod_v1` offload runtime (wpu_mod.h): a host on the slot bus streams
 * a module image in LOAD_BEGIN/LOAD_CHUNK/LOAD_END frames, the bridge
 * verifies it with wpu_verify(), and EXEC frames run it under a bounded
 * fuel budget against caller-owned linear memory.
 *
 * Zero dynamic allocation: slot module buffers, one in-flight load
 * staging image, the VM, and all framing state live inside the
 * caller-owned wpu_bridge_t; the linear-memory arena is caller-supplied
 * at init.  The bridge attaches to a wpu_proto_t
 * through the proto command hook (firmware/wpu-rp2350/include/wpu_bsp.h),
 * so legacy PING/CAPS/ECHO/RESET frames keep working on the same rings.
 *
 * A wire frame carries at most WPU_PAYLOAD_MAX (256) payload bytes while a
 * wpu_mod_v1 image can be up to WPU_BRIDGE_MOD_MAX bytes, hence chunked
 * load.  All multi-byte fields below are little-endian.
 */
#ifndef WPU_RP2350_BRIDGE_H
#define WPU_RP2350_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#include "wpu_bsp.h"
#include "wpu_mod.h"

/* --- Bridge wire opcodes (request types; bit 7 clear) -------------------
 * Append-only, in the free 0x20.. range of the wpu_abi.h type space.
 * Responses set WPU_T_RSP_BIT on the request type. */
#define WPU_BR_T_LOAD_BEGIN 0x20u /* payload: module_id u32, total_len u16 */
#define WPU_BR_T_LOAD_CHUNK 0x21u /* payload: offset u16, data[0..250]     */
#define WPU_BR_T_LOAD_END   0x22u /* payload: empty                        */
#define WPU_BR_T_EXEC       0x23u /* payload: module_id u32, in_len u16,
                                     out_len u16, input[in_len]            */
#define WPU_BR_T_UNLOAD     0x24u /* payload: module_id u32                */
#define WPU_BR_T_RESET_ALL  0x25u /* payload: empty; unload all + zero mem */
#define WPU_BR_T_LIST_MODULES 0x26u /* payload: empty (A2-1571) */
#define WPU_OP_LIST_MODULES WPU_BR_T_LIST_MODULES /* brief alias */
/* A2-1598 multi-frame EXEC (same semantics as EXEC, staged input):
 *   EXEC_BEGIN payload: module_id u32, in_len u16, out_len u16
 *   EXEC_CHUNK payload: offset u16, data[0..250]
 *   EXEC_END   payload: empty (runs the staged input)
 * A single-frame EXEC (<= 248 input bytes) keeps working unchanged.
 *
 * A2-1602 multi-frame output: EXEC_BEGIN may declare out_len up to
 * WPU_BRIDGE_EXEC_OUT_STREAM_MAX (bounded by the module mem_ceiling).
 * When out_len <= WPU_BRIDGE_EXEC_OUT_MAX the EXEC_END response stays
 * byte-for-byte legacy (result u32 + out_len bytes).  When it is larger,
 * EXEC_END returns result u32 + out_len u16 and keeps the output staged;
 * EXEC_READ then drains it in strictly increasing offset order:
 *   EXEC_READ payload: offset u16, req_len u16 (1..248)
 *   EXEC_READ response: offset u16 (echo), then the data bytes. */
#define WPU_BR_T_EXEC_BEGIN 0x27u
#define WPU_BR_T_EXEC_CHUNK 0x28u
#define WPU_BR_T_EXEC_END   0x29u
#define WPU_BR_T_EXEC_READ  0x2Au

/* Single source of truth for the bridge's proto hook mask.  Composite
 * hooks (harness/trace) OR this with their own service mask instead of
 * copying the opcode list, so new opcodes cannot drift out of the gate. */
#define WPU_BR_HOOK_MASK                                                     \
    ((1ull << WPU_BR_T_LOAD_BEGIN) | (1ull << WPU_BR_T_LOAD_CHUNK) |         \
     (1ull << WPU_BR_T_LOAD_END) | (1ull << WPU_BR_T_EXEC) |                 \
     (1ull << WPU_BR_T_EXEC_BEGIN) | (1ull << WPU_BR_T_EXEC_CHUNK) |         \
     (1ull << WPU_BR_T_EXEC_END) | (1ull << WPU_BR_T_EXEC_READ) |            \
     (1ull << WPU_BR_T_UNLOAD) | (1ull << WPU_BR_T_RESET_ALL) |              \
     (1ull << WPU_BR_T_LIST_MODULES))

#define WPU_BR_RSP(t) ((uint8_t)(WPU_T_RSP_BIT | (t)))

/* --- Bridge status codes (frame status byte; append-only block) --------- */
#define WPU_BST_OK           0x00u /* same value as WPU_ST_OK */
#define WPU_BST_NO_MODULE    0x20u /* unknown or unloaded module_id */
#define WPU_BST_BAD_STATE    0x21u /* command invalid in load state */
#define WPU_BST_BAD_OFFSET   0x22u /* chunk offset != bytes received */
#define WPU_BST_TRUNCATED    0x23u /* LOAD_END before total_len received */
#define WPU_BST_VERIFY       0x24u /* wpu_verify() rejected; subcode = err */
#define WPU_BST_OVERFLOW     0x25u /* input/output/total exceeds a bound */
#define WPU_BST_FUEL         0x26u /* header fuel over bridge cap, or VM
                                      fuel exhausted; subcode = err/none */
#define WPU_BST_VM_FAULT     0x27u /* VM trapped; subcode = wpu_mod err */
#define WPU_BST_BAD_PAYLOAD  0x28u /* semantic payload shape invalid */

/* Error responses carry a 1-byte payload: the wpu_mod.h WPU_ERR_* subcode
 * (WPU_OK when not applicable).  Success responses:
 *   LOAD_BEGIN/CHUNK/END/UNLOAD/RESET_ALL: empty payload, status OK
 *   EXEC: payload = result u32 LE, then out_len bytes read back from
 *         linear memory at offset 0.
 *   LIST_MODULES: payload = slot_count u8, entry_count u8, then
 *         entry_count entries of WPU_BR_LIST_ENTRY_LEN bytes each:
 *         module_id u32 LE, code_size u16 LE (header code_len),
 *         exec_count u16 LE (successful execs), flags u8
 *         (WPU_BR_LIST_FLAG_LOADED), slot u8.  Only loaded slots are
 *         listed; the frame is strictly bounded by WPU_PAYLOAD_MAX.
 */

/* --- LIST_MODULES entry layout (A2-1571, append-only) -------------------- */
#define WPU_BR_LIST_ENTRY_LEN 10u /* 4 + 2 + 2 + 1 + 1 */
#define WPU_BR_LIST_FLAG_LOADED 0x01u
#define WPU_BR_LIST_OFF_MOD_ID 0u   /* u32 LE */
#define WPU_BR_LIST_OFF_CODE_SIZE 4u /* u16 LE: header code_len */
#define WPU_BR_LIST_OFF_EXEC_COUNT 6u /* u16 LE: successful execs, saturating */
#define WPU_BR_LIST_OFF_FLAGS 8u    /* u8: WPU_BR_LIST_FLAG_* */
#define WPU_BR_LIST_OFF_SLOT 9u     /* u8: bridge slot index */

/* --- Bounds --------------------------------------------------------------- */
#define WPU_BRIDGE_SLOTS   3u /* A2-1597: three reference modules co-resident */
#define WPU_BRIDGE_MOD_MAX (WPU_HEADER_LEN + WPU_IMPORT_LEN * WPU_IMPORT_MAX + \
                            WPU_CODE_MAX) /* 4208 */
#define WPU_BRIDGE_EXEC_OUT_MAX \
    (WPU_PAYLOAD_MAX - 4u) /* inline EXEC_END result u32 + out_len bytes */
#define WPU_BRIDGE_EXEC_OUT_STREAM_MAX 4096u /* staged output ceiling */
#define WPU_BRIDGE_EXEC_MAX 4096u      /* staged multi-frame input ceiling */
#define WPU_BRIDGE_EXEC_CHUNK_MAX 250u /* EXEC_CHUNK data bytes per frame */
#define WPU_BRIDGE_EXEC_READ_MAX 248u  /* EXEC_READ data bytes per frame */

typedef struct {
    uint32_t module_id;
    uint16_t len;         /* bytes assembled; 0 = empty slot */
    uint8_t loaded;       /* 1 once LOAD_END verified the image */
    uint8_t flags;        /* WPU_BR_LIST_FLAG_* (valid when loaded) */
    uint16_t exec_count;  /* successful execs of this slot, saturating */
    uint8_t image[WPU_BRIDGE_MOD_MAX];
} wpu_bridge_slot_t;

typedef struct {
    uint8_t *mem;        /* caller-owned linear-memory arena */
    size_t mem_cap;      /* arena capacity (>= largest mem_ceiling used) */
    uint32_t fuel_cap;   /* max header fuel accepted at EXEC; 0 = WPU_FUEL_MAX */
    wpu_bridge_slot_t slots[WPU_BRIDGE_SLOTS];
    uint8_t evict_next;  /* deterministic round-robin eviction cursor */
    /* Load state machine (one load in flight at a time).  A2-1823: chunks
     * assemble in load_image, are verified there at LOAD_END, and only a
     * successful verify publishes into load_slot; a malformed or aborted
     * upload never evicts or corrupts a loaded module. */
    uint8_t loading;     /* 1 between LOAD_BEGIN and LOAD_END/abort */
    uint8_t load_slot;   /* slot reserved for the verified publish */
    uint16_t load_total; /* total_len from LOAD_BEGIN */
    uint16_t load_got;   /* contiguous bytes received so far */
    uint32_t load_id;    /* module_id from LOAD_BEGIN */
    uint8_t load_image[WPU_BRIDGE_MOD_MAX]; /* staged, unpublished image */
    /* Multi-frame EXEC staging (A2-1598), one EXEC in flight at a time. */
    uint8_t  exec_staging;   /* 1 between EXEC_BEGIN and EXEC_END/abort */
    uint8_t  exec_out_staged; /* 1: output awaiting EXEC_READ (A2-1602) */
    uint16_t exec_out_len;   /* declared output length from EXEC_BEGIN */
    uint16_t exec_out_got;   /* bytes drained by EXEC_READ so far */
    uint32_t exec_id;        /* module_id from EXEC_BEGIN */
    uint32_t exec_in_len;    /* declared total staged input length */
    uint32_t exec_got;       /* contiguous bytes staged so far */
    wpu_vm_t vm;
    uint32_t execs_ok;
    uint32_t execs_failed;
    uint32_t loads_ok;
    uint32_t loads_rejected;
} wpu_bridge_t;

/* Initialise the bridge over a caller-owned linear-memory arena.
 * `fuel_cap` 0 means WPU_FUEL_MAX; a module whose header fuel exceeds the
 * cap is refused at EXEC time (WPU_BST_FUEL) without running. */
void wpu_bridge_init(wpu_bridge_t *b, uint8_t *mem, size_t mem_cap,
                     uint32_t fuel_cap);

/* Attach the bridge hook to a protocol instance.  Returns 0 on success,
 * -1 on NULL arguments.  After attach, wpu_proto_pump() drives both the
 * legacy commands and the bridge commands on the same rings. */
int wpu_bridge_attach(wpu_bridge_t *b, wpu_proto_t *p);

/* Unload every slot, abort any in-flight load, and zero the arena. */
void wpu_bridge_reset_all(wpu_bridge_t *b);

#endif /* WPU_RP2350_BRIDGE_H */
